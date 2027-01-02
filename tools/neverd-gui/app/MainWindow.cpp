#include "MainWindow.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "AnalysisPlugins.h"
#include "AnalysisProgress.h"
#include "BidiText.h"
#include "BytecodeView.h"
#include "ChooserView.h"
#include "CodeView.h"
#include "CommandInput.h"
#include "ConnectionsDialog.h"
#include "DevicePixels.h"
#include "DiagnosticText.h"
#include "DialogReturnKey.h"
#include "DisassemblyView.h"
#include "Docking.h"
#include "DwarfPromptDialog.h"
#include "ElidedLabel.h"
#include "EmptyState.h"
#include "ExportDataDialog.h"
#include "ExtensionsView.h"
#include "FilePathEdit.h"
#include "FindInViewDialog.h"
#include "FlowLayout.h"
#include "FocusSidebar.h"
#include "FunctionEditDialog.h"
#include "GnomeWindowEdges.h"
#include "GraphView.h"
#include "GuiPluginUiHost.h"
#include "HexView.h"
#include "HighlightLocks.h"
#include "IRHelpText.h"
#include "IRReferenceDialog.h"
#include "IconLabel.h"
#include "Icons.h"
#include "InputFormat.h"
#include "InstructionInspectorDialog.h"
#include "ItemViewActivation.h"
#include "JVMRecoveryDialog.h"
#include "JumpDialog.h"
#include "KeepTranslated.h"
#include "Language.h"
#include "LinkDispatch.h"
#include "ListingView.h"
#include "LoadFileDialog.h"
#include "LocalTypesView.h"
#include "MapPromptDialog.h"
#include "MicrosoftSymbols.h"
#include "ModelScanDialog.h"
#include "ModelessDialog.h"
#include "NavigationBand.h"
#include "ObjectInspectorView.h"
#include "OutputWindow.h"
#include "PathfinderView.h"
#include "PdbPromptDialog.h"
#include "PluginManagerDialog.h"
#include "PluginServices.h"
#include "ProjectDatabase.h"
#include "QuickStartDialog.h"
#include "ReportTable.h"
#include "Resolve.h"
#include "SafetyScanDialog.h"
#include "ScreenRoom.h"
#include "ScriptRecoveryDialog.h"
#include "SecondaryTextDelegate.h"
#include "Session.h"
#include "SetTypeDialog.h"
#include "SettingsKeys.h"
#include "ShortcutHint.h"
#include "SignatureLibrary.h"
#include "SingleLineText.h"
#include "SoftwareUpdateDialog.h"
#include "SymbolTablePromptDialog.h"
#include "Theme.h"
#include "TitleBar.h"
#include "TypeLibrariesView.h"
#include "TypePickerDialog.h"
#include "UnwindInfoDialog.h"
#include "UpdateSettings.h"
#include "WindowActivation.h"
#include "WindowFrame.h"
#include "WorkbenchStyle.h"
#include "WrappingDialog.h"
#include "X87CapabilitiesDialog.h"
#include "mcp/GuiSessionBroker.h"
#include "mcp/McpConnectionManager.h"

#include "neverd/ReleaseIdentity.h"
#include "neverd/sdk/Limits.h"
#include "neverd/sdk/SupportNote.h"
#include "neverd/support/NumericInput.h"
#include "neverd/update/Update.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractTableModel>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QIcon>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QShortcut>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStorageInfo>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QSysInfo>
#include <QTableView>
#include <QTableWidget>
#include <QTextDocument>
#include <QTextStream>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#include <QWindow>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <array>
#include <chrono>
#include <initializer_list>
#include <iterator>
#include <kddockwidgets/Config.h>
#include <kddockwidgets/LayoutSaver.h>
#include <kddockwidgets/core/DockWidget.h>
#include <kddockwidgets/core/DropArea.h>
#include <kddockwidgets/core/FloatingWindow.h>
#include <kddockwidgets/core/Group.h>
#include <kddockwidgets/core/Layout.h>
#include <kddockwidgets/core/MainWindow.h>
#include <kddockwidgets/qtcommon/View.h>
#include <kddockwidgets/qtwidgets/views/FloatingWindow.h>

namespace neverd::gui {
namespace {
using KDDockWidgets::InitialOption;

/// Lock highlight's command for color \p slot.
ActionId lockColorAction(int slot) {
  static_assert(static_cast<int>(ActionId::SearchLockHighlight8) -
                        static_cast<int>(ActionId::SearchLockHighlight1) + 1 ==
                    HighlightLocks::Colors,
                "Actions.def holds one Lock highlight command per color");
  return static_cast<ActionId>(
      static_cast<int>(ActionId::SearchLockHighlight1) + slot);
}

constexpr char LayoutFileName[] = "desktop.json";
enum class DesktopFrame { Keep, Restore };

QWidget *raiseWorkbenchWindow(QWidget *owner) {
  if (owner->isMinimized())
    owner->setWindowState(owner->windowState() & ~Qt::WindowMinimized);
  owner->raise();
  owner->activateWindow();
  return owner;
}

QJsonObject layoutRect(const QRect &rect) {
  return {{"x", rect.x()},
          {"y", rect.y()},
          {"width", rect.width()},
          {"height", rect.height()}};
}

bool restorePanes(QWidget &window, const QByteArray &data,
                  DesktopFrame frame = DesktopFrame::Keep) {
  auto layout = QJsonDocument::fromJson(data).object();
  if (layout.isEmpty())
    return false;

  // A docked or closed tab keeps its last floating rect. Older restores
  // repeatedly scaled these rectangles until detaching could allocate an
  // enormous backing store. Replace only the unusable hint, not the tab's slot.
  const auto *screen = window.screen();
  const auto desktop = screen->virtualGeometry().size();
  const auto oversized = [desktop](const QJsonObject &rect) {
    return rect.value("width").toDouble() > desktop.width() ||
           rect.value("height").toDouble() > desktop.height();
  };
  auto docks = layout.value("allDockWidgets").toArray();
  for (auto item : docks) {
    auto dock = item.toObject();
    auto position = dock.value("lastPosition").toObject();
    if (oversized(position.value("lastFloatingGeometry").toObject())) {
      // With no hint, detaching inherits the dock group's size, which
      // itself can exceed a smaller display. Leave room for the title bar.
      const auto room = screen->availableGeometry();
      QRect fallback({}, fitToScreen(window.size(), room.size()));
      fallback.moveCenter(room.center());
      position.insert("lastFloatingGeometry", layoutRect(fallback));
      dock.insert("lastPosition", position);
      item = dock;
    }
  }
  if (!docks.isEmpty())
    layout.insert("allDockWidgets", docks);

  for (const auto *key : {"mainWindows", "floatingWindows"}) {
    auto windows = layout.value(key).toArray();
    if (windows.isEmpty())
      continue;
    for (auto item : windows) {
      auto saved = item.toObject();
      for (const auto *field : {"geometry", "normalGeometry"}) {
        if (oversized(saved.value(field).toObject())) {
          saved.insert(field, layoutRect(screen->availableGeometry()));
          item = saved;
        }
      }
    }
    layout.insert(key, windows);
  }

  KDDockWidgets::RestoreOptions options;
  if (frame == DesktopFrame::Keep) {
    // Keep the startup / maximized frame. AbsoluteFloatingDockWindows
    // protects open windows, but KDDockWidgets still scales each hidden
    // lastFloatingGeometry by current/saved main size. Use a 1:1 reference.
    options = {KDDockWidgets::RestoreOption_RelativeToMainWindow,
               KDDockWidgets::RestoreOption_AbsoluteFloatingDockWindows};
    auto windows = layout.value("mainWindows").toArray();
    if (!windows.isEmpty() && windows.first().isObject()) {
      auto main = windows.first().toObject();
      const auto *handle = window.windowHandle();
      main.insert("geometry",
                  layoutRect(handle ? handle->geometry() : window.geometry()));
      windows[0] = main;
      layout.insert("mainWindows", windows);
    }
  }
  return KDDockWidgets::LayoutSaver(options).restoreLayout(
      QJsonDocument(layout).toJson(QJsonDocument::Compact));
}

bool loadDesktop(QWidget &window, const QString &path, DesktopFrame frame) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) &&
         restorePanes(window, file.readAll(), frame);
}

/// The level of a session message that reports an error.
constexpr int ErrorMessageLevel = 2;
// Whether the code windows and the disassembly follow each other's cursor.
constexpr char SynchronizeCodeKey[] = "code/synchronize";
constexpr char AnalysisIndicatorKey[] = "analysis/indicator";
constexpr char BinaryProcessorKey[] = "load/binaryProcessor";
constexpr char DocumentationUrl[] =
    "https://github.com/NeverSight/NeverD/blob/dev/docs/gui.md";
// Default proportions of the side and bottom windows, clamped in pixels.
constexpr int
    MinimumFunctionsWidth =
        ::neverd::limits::gui_config::kMainWindowMinimumFunctionsWidth,
    MaximumFunctionsWidth =
        ::neverd::limits::gui_config::kMainWindowMaximumFunctionsWidth;
constexpr double OutputShare = 0.16;
constexpr int MinimumOutputHeight =
                  ::neverd::limits::gui_config::kMainWindowMinimumOutputHeight,
              MaximumOutputHeight =
                  ::neverd::limits::gui_config::kMainWindowMaximumOutputHeight;
constexpr int StatusRefreshMs = 30000;

void sizeFunctionPane(KDDockWidgets::QtWidgets::DockWidget *functions,
                      int width) {
  // Ordinary windows give the function list room for Name, Start and Size.
  // Small screens give the listing and the pseudocode most of the width.
  const double share = width <= 1100 ? 0.18 : 0.28;
  const int target = std::clamp(int(width * share),
                                MinimumFunctionsWidth, MaximumFunctionsWidth);
  const int current = functions->dockWidget()->sizeInLayout().width();
  functions->dockWidget()->resizeInLayout(0, 0, target - current, 0);
}

// Dock identifiers; titles follow the classic window names.
constexpr char FunctionsDock[] = "functions";
constexpr char DisassemblyDock[] = "disassembly-a";
constexpr char HexDock[] = "hex-1";
constexpr char OutputDock[] = "output";
constexpr char OverviewDock[] = "graph-overview";
constexpr char PseudocodeDock[] = "pseudocode-a";
constexpr char RepresentationDock[] = "ir-a";
constexpr char ExtensionsDock[] = "extensions";
constexpr char LocalTypesDock[] = "local-types";
constexpr char TypeLibrariesDock[] = "type-libraries";
constexpr char PathfinderDock[] = "pathfinder";

QString chooserDockId(ChooserKind kind) {
  return QStringLiteral("chooser-%1").arg(int(kind));
}

// Pseudocode contains generated names and literals with no image symbol.
bool isMissingPseudocodeSymbol(const QString &representation,
                               const QString &code) {
  return code == QLatin1String("not_found") &&
         CodeView::isSource(representation);
}

/// Each word may match a different field, in any order.
bool matchesCommand(const QStringList &words, const QString &fields) {
  return std::all_of(words.begin(), words.end(), [&](const QString &word) {
    return fields.contains(word, Qt::CaseInsensitive);
  });
}

// When the reader types an English command from the documentation, let
// them see why a translated title matched. Keys and scopes need no alias.
QString commandAlias(const QStringList &words, const QString &label,
                     const QString &source) {
  for (const auto &word : words)
    if (!label.contains(word, Qt::CaseInsensitive) &&
        source.contains(word, Qt::CaseInsensitive))
      return source;
  return {};
}

/// Open on whole rows once the count or the first status tip is in place.
/// Filtering and manual resizing must not move the dialog.
int fitCommandRows(QDialog &dialog, QAbstractItemView &view,
                   int headerHeight = 0) {
  dialog.layout()->activate();
  const int row = view.sizeHintForRow(0);
  const int room = view.contentsRect().height() - headerHeight;
  // A hidden dialog defers laying out its children after resize(). Take
  // both measurements now or the last filtered row can be partly hidden.
  const int chrome = dialog.height() - room;
  if (row > 0 && room >= row)
    dialog.resize(dialog.width(), dialog.height() - room % row);
  return chrome;
}

/// A popup must consume shortcuts before its owning analysis pane sees them.
class CommandPaletteDialog final : public QDialog {
public:
  using QDialog::QDialog;
  QListWidget *const commands = new QListWidget(this);

protected:
  bool event(QEvent *event) override {
    if (event->type() == QEvent::ShortcutOverride) {
      event->accept();
      return true;
    }
    return QDialog::event(event);
  }
};

// Put the target beside the label and the secondary controls beside the
// buttons rather than taking another line from the editor.
QHBoxLayout *annotationRows(QInputDialog &dialog, const QString &caption,
                            const QString &glyph, const QString &target,
                            bool isAddress) {
  auto *heading = inputHeading(dialog, caption, glyph);
  auto *layout = qobject_cast<QBoxLayout *>(dialog.layout());
  auto *buttons = dialog.findChild<QDialogButtonBox *>();
  if (!heading || !buttons || layout->indexOf(buttons) < 0) {
    dialog.setLabelText(caption + QLatin1Char(' ') + target);
    return nullptr;
  }
  heading->addStretch();
  auto *location = new QLabel(target, &dialog);
  location->setObjectName(QStringLiteral("annotationTarget"));
  location->setTextFormat(Qt::PlainText);
  location->setProperty("statusLine", true);
  if (isAddress) {
    location->setLayoutDirection(Qt::LeftToRight);
    location->setFont(codeColumnFont());
    location->setTextInteractionFlags(Qt::TextSelectableByMouse);
  }
  heading->addWidget(location);

  layout->removeWidget(buttons);
  // The translated action and its keyboard hint must still fit at minimum
  // width.
  buttons->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
  auto *footer = new QHBoxLayout;
  auto *details = new QHBoxLayout;
  footer->addLayout(details, 1);
  footer->addWidget(buttons);
  layout->addLayout(footer);
  layout->setSizeConstraint(QLayout::SetMinimumSize);
  return details;
}

std::optional<QString> editName(QWidget *parent, const QString &title,
                                std::optional<Address> address,
                                const QString &current) {
  QInputDialog dialog(parent);
  dialog.setObjectName(QStringLiteral("renameDialog"));
  dialog.setWindowTitle(title);
  dialog.setTextValue(current);
  dialog.setOkButtonText(MainWindow::tr("Rename"));
  const QString target =
      address ? displayAddress(*address) : MainWindow::tr("Local variable");
  auto *details =
      annotationRows(dialog, MainWindow::tr("New name:"),
                     QStringLiteral("names"), target, address.has_value());
  if (auto *field = dialog.findChild<QLineEdit *>(); field && details) {
    field->setAccessibleDescription(target);
    field->setClearButtonEnabled(true);
    if (!current.isEmpty()) {
      auto *restore = makeRowTool(&dialog, rowIcon(QStringLiteral("undo")));
      restore->setObjectName(QStringLiteral("renameRestore"));
      restore->setToolTip(MainWindow::tr("Restore original name"));
      restore->setAccessibleName(restore->toolTip());
      restore->setAccessibleDescription(current);
      restore->setEnabled(false);
      details->addWidget(restore);
      auto *original = new ElidedLabel(&dialog);
      original->setObjectName(QStringLiteral("renameOriginal"));
      original->setProperty("statusLine", true);
      original->setFont(codeColumnFont());
      original->setAlignment(QStyle::visualAlignment(
          dialog.layoutDirection(), Qt::AlignLeading | Qt::AlignVCenter));
      original->setFullText(current);
      original->setMinimumWidth(
          std::min(original->fontMetrics().horizontalAdvance(current),
                   original->fontMetrics().horizontalAdvance(
                       QStringLiteral("name…01"))));
      original->setToolTip(Qt::convertFromPlainText(current));
      details->addWidget(original, 1);
      QObject::connect(field, &QLineEdit::textChanged, restore,
                       [restore, current](const QString &text) {
                         restore->setEnabled(text != current);
                       });
      QObject::connect(restore, &QToolButton::clicked, field, [field, current] {
        field->setText(current);
        field->setFocus();
        field->selectAll();
      });
    }
  }
  if (dialog.exec() != QDialog::Accepted)
    return std::nullopt;
  return dialog.textValue().trimmed();
}

std::optional<QString> editComment(QWidget *parent, const QString &current,
                                   std::optional<Address> address,
                                   int sourceLine) {
  QInputDialog dialog(parent);
  dialog.setObjectName(QStringLiteral("commentDialog"));
  dialog.setWindowTitle(MainWindow::tr("Edit comment"));
  dialog.setOption(QInputDialog::UsePlainTextEditForTextInput);
  dialog.setTextValue(current);
  const QString target =
      address ? displayAddress(*address)
              : MainWindow::tr("Source line %1").arg(sourceLine + 1);
  auto *details = annotationRows(dialog, MainWindow::tr("Comment:"),
                                 QStringLiteral("comment_repeatable"), target,
                                 address.has_value());
  if (auto *field = dialog.findChild<QPlainTextEdit *>(); field && details) {
    field->setAccessibleDescription(target);
    auto *lines = new QLabel(&dialog);
    lines->setObjectName(QStringLiteral("commentLines"));
    lines->setProperty("statusLine", true);
    details->addWidget(lines);
    const auto refresh = [lines, field] {
      // A soft wrap is not another line in the saved comment.
      const int count = field->document()->isEmpty() ? 0 : field->blockCount();
      lines->setText(MainWindow::tr("Lines: %1").arg(count));
    };
    QObject::connect(field, &QPlainTextEdit::textChanged, lines, refresh);
    refresh();

    const QKeySequence apply(Qt::CTRL | Qt::Key_Return);
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    setShortcutHint(*buttons->button(QDialogButtonBox::Ok), apply);
    for (const auto &key : {apply, QKeySequence(Qt::CTRL | Qt::Key_Enter)}) {
      auto *shortcut = new QShortcut(key, field);
      shortcut->setContext(Qt::WidgetWithChildrenShortcut);
      QObject::connect(shortcut, &QShortcut::activated, &dialog,
                       &QDialog::accept);
    }
  }
  if (dialog.exec() != QDialog::Accepted)
    return std::nullopt;
  return dialog.textValue();
}

std::optional<QString> bookmarkDescription(QWidget *parent, Address address,
                                           bool rename,
                                           const QString &initial) {
  QDialog dialog(parent);
  dialog.setObjectName(QStringLiteral("bookmarkDialog"));
  dialog.setWindowTitle(rename ? MainWindow::tr("Rename bookmark")
                               : MainWindow::tr("Mark position"));
  auto *layout = new QVBoxLayout(&dialog);
  auto *heading = new QHBoxLayout;
  auto *label = new QLabel(MainWindow::tr("Description:"), &dialog);
  heading->addWidget(new IconLabel(icon(QStringLiteral("bookmark")), &dialog));
  heading->addWidget(label);
  heading->addStretch();
  auto *location = new QLabel(displayAddress(address), &dialog);
  location->setObjectName(QStringLiteral("bookmarkAddress"));
  location->setProperty("statusLine", true);
  location->setTextInteractionFlags(Qt::TextSelectableByMouse);
  location->setLayoutDirection(Qt::LeftToRight);
  location->setFont(codeColumnFont());
  heading->addWidget(location);
  layout->addLayout(heading);
  auto *field = new QLineEdit(initial, &dialog);
  field->setObjectName(QStringLiteral("bookmarkDescription"));
  field->setClearButtonEnabled(true);
  label->setBuddy(field);
  field->setAccessibleName(label->text());
  field->setAccessibleDescription(location->text());
  layout->addWidget(field);
  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  buttons->button(QDialogButtonBox::Ok)
      ->setText(rename ? MainWindow::tr("Rename")
                       : MainWindow::tr("Mark position"));
  layout->addWidget(buttons);
  QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog,
                   &QDialog::accept);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog,
                   &QDialog::reject);
  dialog.resize(::neverd::limits::gui_config::kMainWindowInputDialogWidth,
                dialog.sizeHint().height());
  field->setFocus();
  field->selectAll();
  if (dialog.exec() != QDialog::Accepted)
    return std::nullopt;
  return field->text();
}

/// Browse references while keeping the originating analysis pane usable.
/// The buttons of a dialog that states one correction: Reset, then Cancel and
/// Apply.
struct CorrectionButtons {
  QDialogButtonBox *box;
  QPushButton *apply;
  QPushButton *reset;
};

/// Apply is the step that comes next: it follows Cancel, as every dialog's
/// primary action does, and takes Return while it can act.  Reset discards
/// what the user stated, so it stands apart and never takes the key.  Left
/// to Qt, Reset was the default as the first push button, and Apply, with a
/// role of its own, stood before Cancel.
CorrectionButtons correctionButtons(QDialog &dialog) {
  auto *box =
      new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel |
                               QDialogButtonBox::Reset,
                           &dialog);
  auto *apply = box->button(QDialogButtonBox::Apply);
  auto *reset = box->button(QDialogButtonBox::Reset);
  box->removeButton(apply);
  box->addButton(apply, QDialogButtonBox::AcceptRole);
  apply->setDefault(true);
  reset->setAutoDefault(false);
  QObject::connect(apply, &QPushButton::clicked, &dialog, &QDialog::accept);
  QObject::connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  return {box, apply, reset};
}

// The file is checked on submit, never on each keystroke. An edit retires
// the hint for that field, or the engine's answer for the previous form.
class SectionFeedback final : public QHBoxLayout {
public:
  SectionFeedback(QFormLayout *form, QWidget *parent)
      : form_(form),
        mark_(new IconLabel(icon(QStringLiteral("message_critical")), parent)),
        note_(new QLabel(parent)) {
    note_->setObjectName(QStringLiteral("sectionError"));
    note_->setTextFormat(Qt::PlainText);
    note_->setWordWrap(true);
    note_->setProperty("statusLine", true);
    mark_->hide();
    addWidget(mark_, 0, Qt::AlignTop);
    addWidget(note_, 1);
  }

  void report(const QString &text, QWidget *field = nullptr) {
    if (invalid_ && invalid_ != field)
      describe(invalid_, {});
    invalid_ = field;
    mark_->setVisible(!text.isEmpty());
    setStatusMessage(*note_, *mark_, text);
    if (field) {
      describe(field, text);
      field->setFocus(Qt::OtherFocusReason);
    }
  }

  void edited(QWidget *field) {
    if (!invalid_ || invalid_ == field)
      report({});
  }

private:
  void describe(QWidget *field, const QString &text) {
    auto *caption = static_cast<QLabel *>(form_->labelForField(field));
    setStatusTone(*caption,
                  text.isEmpty() ? QString() : QStringLiteral("error"));
    field->setAccessibleDescription(text);
  }

  QFormLayout *form_;
  IconLabel *mark_;
  QLabel *note_;
  QWidget *invalid_ = nullptr;
};

// A narrow form needs more height when the summary or a field wraps.
// QDialog otherwise lets the rows squeeze below the height of their text.
class DataPresentationDialog final : public QDialog {
public:
  using QDialog::QDialog;

protected:
  bool event(QEvent *event) override {
    const bool handled = QDialog::event(event);
    if ((event->type() == QEvent::Resize ||
         event->type() == QEvent::LayoutRequest) &&
        hasHeightForWidth()) {
      const int needed = heightForWidth(width());
      if (needed != minimumHeight())
        setMinimumHeight(needed);
    }
    return handled;
  }
};

QDialogButtonBox *jumpButtons(QDialog *dialog) {
  // Cancel stops a pending search. Close dismisses the whole list.
  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Close, dialog);
  buttons->button(QDialogButtonBox::Ok)->setText(JumpDialog::tr("Jump"));
  QObject::connect(buttons, &QDialogButtonBox::accepted, dialog,
                   &QDialog::accept);
  QObject::connect(buttons, &QDialogButtonBox::rejected, dialog,
                   &QDialog::reject);
  return buttons;
}

/// References and Jump lists can both open before their first destination
/// arrives. Keep the address, the button and row activation in step.
class JumpChooserDialog final : public WrappingDialog {
public:
  JumpChooserDialog(Session &session, const AddressSpace &space,
                    ChooserKind kind, const QIcon &symbol, QWidget *parent)
      : WrappingDialog(parent),
        chooser(new ChooserView(session, space, kind, this,
                                ChooserView::Filter::Pinned)) {
    setWindowIcon(symbol);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(chooser);
    if (chooser->model().filterable())
      navigateFromFilter(*chooser->filterEditor(), *chooser->table());

    auto *footer = new FlowLayout;
    auto *target = new JumpTarget(symbol, session.bitness(), this);
    footer->addWidget(target);
    auto *buttons = jumpButtons(this);
    auto *jump = buttons->button(QDialogButtonBox::Ok);
    jump->setEnabled(false);
    footer->addWidget(buttons);
    footer->setAlignment(buttons, Qt::AlignTrailing);
    layout->addLayout(footer);

    // A result can still be painted during the filter delay. Retire its
    // destination immediately, including for a double-click or Return.
    const auto updateTarget = [this, target, jump] {
      const auto address =
          chooser->filterEditor()->text().trimmed() == chooser->model().filter()
              ? chooser->currentAddress()
              : std::nullopt;
      target->setAddress(address);
      jump->setEnabled(address.has_value());
    };
    connect(chooser, &ChooserView::activated, jump, &QPushButton::click);
    connect(chooser->filterEditor(), &QLineEdit::textChanged, this,
            updateTarget);
    connect(chooser->table()->selectionModel(),
            &QItemSelectionModel::currentChanged, this, updateTarget);
    connect(&chooser->model(), &ChooserModel::totalChanged, this,
            [this, updateTarget](int total) {
              auto *table = chooser->table();
              if (total && !table->currentIndex().isValid())
                table->setCurrentIndex(chooser->model().index(0, 0));
              updateTarget();
            });
    // The current row may have been a placeholder when it gained focus.
    connect(&chooser->model(), &QAbstractItemModel::dataChanged, this,
            updateTarget);
    chooser->table()->setFocus();
  }

  ChooserView *const chooser;
};

/// A local's source occurrences already belong to the loaded code document.
/// Keep their rows in a model so a large function need not allocate table
/// widgets or trigger a binary reference-index query for every occurrence.
class LocalReferencesModel final : public QAbstractTableModel {
public:
  LocalReferencesModel(QVector<CodeText::LocalReference> references,
                       QStringList headers, QObject *parent)
      : QAbstractTableModel(parent), references_(std::move(references)),
        headers_(std::move(headers)) {}
  int rowCount(const QModelIndex &parent = {}) const override {
    return parent.isValid() ? 0 : int(references_.size());
  }
  int columnCount(const QModelIndex &parent = {}) const override {
    return parent.isValid() ? 0 : 3;
  }
  QVariant data(const QModelIndex &index, int role) const override {
    if (!index.isValid() || index.row() >= references_.size() ||
        index.column() >= 3)
      return {};
    const auto &reference = references_[index.row()];
    if (role == Qt::DisplayRole) {
      if (index.column() == 0)
        return reference.line + 1;
      if (index.column() == 1)
        return reference.column + 1;
      return reference.text;
    }
    if (role == Qt::ToolTipRole)
      return Qt::mightBeRichText(reference.text)
                 ? Qt::convertFromPlainText(reference.text)
                 : reference.text;
    if (role == Qt::ForegroundRole && index.column() < 2)
      return Theme::instance().color(ColorRole::ChooserMetadata);
    if (role == Qt::FontRole && index.column() == 2)
      return codeColumnFont();
    if (role == Qt::TextAlignmentRole && index.column() < 2)
      return int(Qt::AlignRight | Qt::AlignVCenter);
    return {};
  }
  QVariant headerData(int section, Qt::Orientation orientation,
                      int role) const override {
    if (orientation == Qt::Horizontal && role == Qt::DisplayRole &&
        section >= 0 && section < headers_.size())
      return headers_[section];
    return {};
  }
  const CodeText::LocalReference *reference(int row) const {
    return row >= 0 && row < references_.size() ? &references_[row] : nullptr;
  }

private:
  QVector<CodeText::LocalReference> references_;
  QStringList headers_;
};

class LocalReferenceCode final : public QStyledItemDelegate {
public:
  LocalReferenceCode(ReportTable *table, const LocalReferencesModel *model)
      : QStyledItemDelegate(table), table_(table), model_(model) {}

  void paint(QPainter *painter, const QStyleOptionViewItem &option,
             const QModelIndex &index) const override {
    QStyleOptionViewItem item(option);
    table_->initCellStyle(item, index);
    const auto &use = *model_->reference(index.row());
    paintOccurrence(*painter, item, use.column, use.end - use.begin);
  }

private:
  ReportTable *table_;
  const LocalReferencesModel *model_;
};

/// Keep the reading columns still when filtering hides the scrollbar.
class ShortcutList final : public QTreeWidget {
public:
  using QTreeWidget::QTreeWidget;

protected:
  void resizeEvent(QResizeEvent *event) override {
    QTreeWidget::resizeEvent(event);
    const int gutter = verticalScrollBar()->sizeHint().width();
    text_.fit(*header(), maximumViewportSize().width() - gutter);
  }

private:
  TableTextWidths text_{0};
};

/// Keep "Unassigned" in the model for search and accessibility, without
/// repeating the same word down the shortcut column.
class ShortcutDelegate final : public QStyledItemDelegate {
public:
  static constexpr int UnassignedRole = Qt::UserRole + 1;
  static constexpr int SourceTitleRole = Qt::UserRole + 2;
  static constexpr int LabelsRole = Qt::UserRole + 3;
  using QStyledItemDelegate::QStyledItemDelegate;

  QSize sizeHint(const QStyleOptionViewItem &option,
                 const QModelIndex &index) const override {
    auto size = QStyledItemDelegate::sizeHint(option, index);
    if (index.column() == 1 && !index.data(UnassignedRole).toBool())
      size =
          size.expandedTo(keyHintsSize(option.fontMetrics,
                                       index.data(LabelsRole).toStringList()) +
                          QSize(2 * margin, 0));
    return size;
  }

  bool helpEvent(QHelpEvent *event, QAbstractItemView *view,
                 const QStyleOptionViewItem &option,
                 const QModelIndex &index) override {
    if (event->type() == QEvent::ToolTip && index.column() == 1 &&
        !index.data(UnassignedRole).toBool()) {
      // Scrolling can hide a binding even in a column wide enough for both.
      const auto hint =
          keyBounds(option, index.data(LabelsRole).toStringList());
      if (!hint.isEmpty() && view->viewport()->rect().contains(hint))
        return false;
    }
    return QStyledItemDelegate::helpEvent(event, view, option, index);
  }

  void paint(QPainter *painter, const QStyleOptionViewItem &option,
             const QModelIndex &index) const override {
    if (index.column() != 1 || index.data(UnassignedRole).toBool())
      return QStyledItemDelegate::paint(painter, option, index);
    QStyleOptionViewItem item = option;
    initStyleOption(&item, index);
    const auto keys = index.data(LabelsRole).toStringList();
    const auto hint = keyBounds(item, keys);
    if (hint.isEmpty())
      return QStyledItemDelegate::paint(painter, option, index);
    // Let the view paint selection and focus; the cap is just the label.
    item.text.clear();
    const auto *style =
        item.widget ? item.widget->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, item.widget);
    const auto role = item.state & QStyle::State_Selected
                          ? QPalette::HighlightedText
                          : QPalette::Text;
    painter->save();
    painter->setFont(item.font);
    paintKeyHints(*painter, hint, keys, item.direction,
                  item.palette.color(role));
    painter->restore();
  }

private:
  static constexpr int margin = ::neverd::limits::gui_config::kKeyHintInset;

  static QRect keyBounds(const QStyleOptionViewItem &item,
                         const QStringList &keys) {
    const auto bounds = item.rect.adjusted(margin, 0, -margin, 0);
    const auto size = keyHintsSize(item.fontMetrics, keys);
    if (size.width() > bounds.width())
      return {};
    return QStyle::alignedRect(
        item.direction, Qt::AlignLeading | Qt::AlignVCenter, size, bounds);
  }

protected:
  void initStyleOption(QStyleOptionViewItem *option,
                       const QModelIndex &index) const override {
    QStyledItemDelegate::initStyleOption(option, index);
    if (index.column() == 2) {
      option->palette.setColor(QPalette::Text,
                               Theme::instance().chrome("SecondaryText"));
    } else if (index.data(UnassignedRole).toBool()) {
      option->text = QStringLiteral("—");
      option->palette.setColor(
          QPalette::Text, option->palette.color(QPalette::PlaceholderText));
    } else if (index.column() == 1) {
      // Preserve key order when a narrow column falls back to plain text.
      option->text = leftToRight(option->text);
    }
  }
};
} // namespace

MainWindow::MainWindow(Session &session, McpConnectionManager &mcp,
                       GuiSessionBroker &broker,
                       const QString &bundledHarnessManifest)
    : KDDockWidgets::QtWidgets::MainWindow(QStringLiteral("NeverDMainWindow")),
      session_(session), mcp_(mcp), broker_(broker), actions_(this) {
  instance_ = this;
  synchronizeCode_ = QSettings().value(SynchronizeCodeKey, true).toBool();
  // While the code windows show fast pseudocode, the analysis replica reads
  // the whole program's fast text ahead of their pages.
  session_.setFastViews(SourceDefaults::instance().fast());
  connect(&SourceDefaults::instance(), &SourceDefaults::fastChanged, this,
          [this] { session_.setFastViews(SourceDefaults::instance().fast()); });
  frame_ = WindowFrame::attach(*this);
  setWindowIcon(icon(QStringLiteral("app")));
  setCenterWidgetMargins(dockAreaMargins());
  setAcceptDrops(true);
  // Mouse Back/Forward buttons walk the navigation history anywhere inside.
  qApp->installEventFilter(this);
  buildMenusAndToolbars();
  buildDocks();
  pluginUi_ = new GuiPluginUiHost(
      *this, session_,
      [this] { return pluginViewArea(*this, centralWidget()); },
      [this](const QString &address) {
        if (const auto parsed = parseAddress(address))
          navigate(*parsed);
      });
  plugins_ = new AnalysisPlugins(session_, actions_, nullptr,
                                 bundledHarnessManifest, pluginUi_);
  plugins_->setSelectionProvider(
      [this, last = QJsonObject{}, epoch = quint64{}]() mutable {
        if (epoch != session_.epoch()) {
          epoch = session_.epoch();
          last = {};
        }
        if (pluginUi_ && pluginUi_->contains(commandFocusWidget()) &&
            !last.isEmpty())
          return last;
        QJsonObject selection;
        auto address = currentAddress();
        auto function = currentFunction();
        if (auto *code = focusedCodeView()) {
          function = code->text()->function();
          address = code->text()->currentAddress();
          if (!address)
            address = function;
        } else if (auto *chooser = focusedChooser()) {
          address = chooser->currentAddress();
          function = chooser->model().kind() == ChooserKind::Functions
                         ? address
                         : std::nullopt;
        }
        if (address)
          selection.insert("address", hexAddress(*address));
        if (function)
          selection.insert("function_address", hexAddress(*function));
        QString text;
        if (auto *chooser = focusedChooser())
          text = chooser->selectedText();
        else if (auto *code = focusedCodeView())
          text = code->text()->selectedText();
        else
          text = disassembly_->selectedText();
        selection.insert(
            "selection_text",
            text.left(::neverd::limits::gui::plugin::kMaxSelectionCharacters));
        last = selection;
        return selection;
      });
  auto *pluginDock =
      makeDock(QStringLiteral("analysisPlugins"), QT_TR_NOOP("Plugin tasks"),
               QStringLiteral("extensions"), plugins_);
  menuBar()->insertMenu(actions_.menu(QStringLiteral("Help"))->menuAction(),
                        plugins_->menu());
  connect(plugins_, &AnalysisPlugins::showRequested, this,
          [this, pluginDock] { openDock(pluginDock); });
  connect(plugins_, &AnalysisPlugins::navigateRequested, this,
          &MainWindow::navigate);
  connect(plugins_, &AnalysisPlugins::message, output_, &OutputWindow::append);
  // Reports belong to the current processor mapping, not to a background
  // task or a separately opened document. Never interpret plugin text as HTML.
  auto *reports = new QMenu(plugins_);
  reports->setObjectName(QStringLiteral("processorReports"));
  connect(plugins_->menu(), &QMenu::aboutToShow, this, [this, reports] {
    reports->clear();
    const auto &metadata = session_.metadata();
    const auto items = metadata.value("processor_reports").toObject();
    const auto title = metadata.value("processor_plugin").toString();
    reports->setTitle(title);
    reports->menuAction()->setVisible(!items.isEmpty() && !hasBytecode());
    if (!plugins_->menu()->actions().contains(reports->menuAction()))
      plugins_->menu()->addMenu(reports);
    for (const auto &key : items.keys()) {
      auto *action = reports->addAction(key);
      connect(action, &QAction::triggered, this,
              [this, key, title, epoch = session_.epoch()] {
                if (epoch != session_.epoch() || !session_.loaded() ||
                    hasBytecode())
                  return;
                const auto id = QStringLiteral("processorReport");
                auto *dock = docks_.value(id);
                if (!dock) {
                  auto *text = new QPlainTextEdit;
                  text->setObjectName(id);
                  text->setReadOnly(true);
                  text->setLineWrapMode(QPlainTextEdit::NoWrap);
                  dock =
                      makeDock(id, nullptr, QStringLiteral("text_view"), text);
                  connect(&session_, &Session::stateChanged, text,
                          [this, dock, text] {
                            if (!session_.loaded() ||
                                text->property("epoch").toULongLong() !=
                                    session_.epoch()) {
                              text->clear();
                              dock->forceClose();
                            }
                          });
                }
                auto *text = qobject_cast<QPlainTextEdit *>(dock->widget());
                text->setProperty("epoch", QVariant::fromValue(epoch));
                text->setFont(Theme::instance().codeFont());
                text->setPlainText(session_.metadata()
                                       .value("processor_reports")
                                       .toObject()
                                       .value(key)
                                       .toString());
                dock->setTitle(title + QStringLiteral(" — ") + key);
                openDock(dock);
                text->setFocus();
              });
    }
  });
  buildStatusBar();
  connectSession();
  microsoftSymbols_ = new MicrosoftSymbols(session_, this);
  signatureLibrary_ = new SignatureLibrary(session_, this);
  connect(&session_, &Session::stateChanged, this, [this] {
    if (debugPromptPending_ && session_.connected()) {
      auto [path, options] = *std::exchange(debugPromptPending_, std::nullopt);
      openAskingForDebugInfo(path, options);
    }
    if (loaderPromptPending_ && session_.connected())
      chooseLoader(*std::exchange(loaderPromptPending_, std::nullopt));
    if (asksBeforeShowing_ && !session_.connected() && !session_.starting() &&
        !debugPromptPending_ && !loaderPromptPending_)
      showWorkbench();
  });
  // A worker that cannot start leaves no question to ask; the workbench
  // shows the error instead of staying hidden.
  connect(&session_, &Session::message, this,
          [this](const QString &, int level) {
            if (level >= ErrorMessageLevel && debugPromptPending_ &&
                !session_.connected()) {
              auto [path, options] =
                  *std::exchange(debugPromptPending_, std::nullopt);
              openNow(path, options);
            }
            if (level >= ErrorMessageLevel && loaderPromptPending_ &&
                !session_.connected()) {
              closesWithoutFile_ = false;
              openNow(*std::exchange(loaderPromptPending_, std::nullopt), {});
            }
          });
  connectActions();
  focusSequenceTimer_.setSingleShot(true);
  focusSequenceTimer_.setInterval(
      ::neverd::limits::gui_config::kFocusModeSequenceTimeoutMs);
  connect(&focusSequenceTimer_, &QTimer::timeout, this,
          &MainWindow::resetFocusSequence);
  connect(qApp, &QApplication::focusChanged, this,
          [this](QWidget *previous, QWidget *current) {
            resetFocusSequence();
            if (!previous || !pluginUi_ || pluginUi_->contains(previous) ||
                !pluginUi_->contains(current))
              return;
            QScopedValueRollback<QPointer<QWidget>> focus(contextMenuFocus_,
                                                          previous);
            session_.pluginServices().refreshContext();
          });
  // Other programs find this window and open links in it, as in IDA 9.4.
  instanceGeneration_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
  instances_.setInfo([this] { return instanceInfo(); });
  // The workbench owns navigation, edit approval and receipts. The optional
  // chat plugin only supplies the command to send an observation back.
  instances_.setHandoffHandler(
      {"location", "document", "rename", "undo", "receipt"},
      [this](auto *peer, const auto &request) {
        handleHandoff(peer, request);
      });
  if (!bundledHarnessManifest.isEmpty()) {
    pluginUi_->locateDocument = [this](const QJsonObject &position) {
      return locateDocument(position);
    };
    pluginUi_->previewObservation = [this](QWidget *owner,
                                           const QString &question) {
      previewObservation(owner, question);
    };
  }
  instances_.setRaiseHandler([this](const QString &token) {
    useActivationToken(token);
    raiseWorkspace();
  });
  instances_.setLinkHandler(
      [this](const DeepLink &link, std::function<void(const QString &)> done) {
        raiseWorkspace();
        openLink(link, std::move(done));
      });
  if (!instances_.start() &&
      !QSettings().value(settings::InstancesDisabled, false).toBool())
    output_->append(tr("Other programs cannot open links in this window: %1")
                        .arg(instances_.errorString()),
                    1);
  statusTimer_.setInterval(StatusRefreshMs);
  connect(&statusTimer_, &QTimer::timeout, this, &MainWindow::updateStatusBar);
  statusTimer_.start();
  updateActions();
  updateTitle();
  updateStatusBar();
}

bool MainWindow::eventFilter(QObject *object, QEvent *event) {
#ifdef Q_OS_MACOS
  // Cocoa reports Dock reopen even when the application is already active.
  // AppKit does not restore our frameless greeting as a native main window.
  if (object == qApp && event->type() == QEvent::ApplicationActivate &&
      quickStart_ && quickStart_->isMinimized())
    showQuickStart();
#endif
  if (event->type() == QEvent::Close && focusSidebar_ &&
      object == focusSidebar_->window()) {
    // Closing the temporary workspace exits focus mode instead of closing
    // all its docks. Restore after the caption/desktop close callback unwinds.
    event->ignore();
    const QPointer<FocusSidebar> sidebar = focusSidebar_;
    QTimer::singleShot(0, this, [this, sidebar] {
      if (sidebar && sidebar == focusSidebar_)
        leaveFocusMode();
    });
    return true;
  }
  const auto inWorkbench = [this](QWidget *widget) {
    if (!widget)
      return false;
    if (widget->window() == this)
      return true;
    // Floating docks belong to this session, but have their own window.
    return std::any_of(docks_.cbegin(), docks_.cend(), [widget](auto *dock) {
      return widget == dock || dock->isAncestorOf(widget);
    });
  };
  if (event->type() == QEvent::ShortcutOverride ||
      event->type() == QEvent::KeyPress) {
    auto *key = static_cast<QKeyEvent *>(event);
    auto *widget = qobject_cast<QWidget *>(object);
    bool analysis = false;
    if (inWorkbench(widget) && !QApplication::activeModalWidget())
      for (auto *parent = widget; parent; parent = parent->parentWidget()) {
        if (qobject_cast<QLineEdit *>(parent) ||
            qobject_cast<QPlainTextEdit *>(parent) ||
            qobject_cast<QComboBox *>(parent))
          break;
        if (qobject_cast<ListingView *>(parent) ||
            qobject_cast<GraphView *>(parent) ||
            qobject_cast<CodeText *>(parent)) {
          analysis = true;
          break;
        }
      }
    const bool sequenceKey =
        analysis && key->key() == Qt::Key_F &&
        key->modifiers() == Qt::NoModifier &&
        actions_.action(ActionId::ViewFocusMode)->isEnabled();
    if (sequenceKey) {
      // Handle deliberate taps here so native auto-repeat cannot complete
      // the multi-key shortcut, and text inputs keep their ordinary typing.
      key->accept();
      if (event->type() == QEvent::ShortcutOverride || key->isAutoRepeat())
        return true;
      if (focusSequenceView_ != QApplication::focusWidget())
        resetFocusSequence();
      focusSequenceView_ = QApplication::focusWidget();
      if (++focusSequenceCount_ ==
          ::neverd::limits::gui_config::kFocusModeSequenceLength) {
        resetFocusSequence();
        actions_.action(ActionId::ViewFocusMode)->trigger();
      } else {
        focusSequenceTimer_.start();
      }
      return true;
    }
    // Native keyboard input first reaches a QWindow, then its focus widget.
    // Only the final widget delivery may break a sequence; clearing on the
    // QWindow delivery made each real tap start over at one.
    if (widget && focusSequenceCount_)
      resetFocusSequence();
  }
  if (event->type() == QEvent::MouseButtonPress && focusSequenceCount_)
    resetFocusSequence();
  // The quick start shows what a drop would do while a file is over it.
  if (event->type() == QEvent::DragLeave || event->type() == QEvent::Drop)
    if (auto *start = qobject_cast<QuickStartDialog *>(quickStart_.data())) {
      auto *widget = qobject_cast<QWidget *>(object);
      if (widget && (widget == start || start->isAncestorOf(widget)))
        start->showDropTarget(false);
    }
  if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove ||
      event->type() == QEvent::Drop) {
    auto *widget = qobject_cast<QWidget *>(object);
    auto *drop = static_cast<QDropEvent *>(event);
    const bool quickStart =
        widget && quickStart_ &&
        (widget == quickStart_ || quickStart_->isAncestorOf(widget));
    const bool workbench = inWorkbench(widget) || quickStart;
    auto *modal = QApplication::activeModalWidget();
    if (workbench && (!modal || (quickStart && modal == quickStart_)) &&
        drop->mimeData()->hasUrls()) {
      handleFileDrop(widget, drop,
                     quickStart
                         ? qobject_cast<QuickStartDialog *>(quickStart_.data())
                         : nullptr);
      return true;
    }
  }
  if (event->type() == QEvent::MouseButtonPress) {
    auto *widget = qobject_cast<QWidget *>(object);
    const auto button = static_cast<QMouseEvent *>(event)->button();
    if (inWorkbench(widget) &&
        (button == Qt::BackButton || button == Qt::ForwardButton)) {
      actions_
          .action(button == Qt::BackButton ? ActionId::JumpBack
                                           : ActionId::JumpForward)
          ->trigger();
      return true;
    }
  }
  if (event->type() == QEvent::Show) {
    if (auto *input = qobject_cast<QInputDialog *>(object))
      input->setMinimumWidth(
          ::neverd::limits::gui_config::kMainWindowInputDialogWidth);
    // Review pages replace Output and can add their own controls later
    // (for example, an edit bar or a nested comparison review).
    if (auto *button = qobject_cast<QAbstractButton *>(object);
        pluginUi_ && button && inReview(button))
      pluginUi_->keepClear(*button);
  }
  if (auto *code = qobject_cast<CodeView *>(object)) {
    // Reopening rejoins this pane's analysis or reads its completed result,
    // independently of the assembly cursor.
    if (event->type() == QEvent::Show) {
      const QPointer<CodeView> view = code;
      QTimer::singleShot(0, this, [view] {
        if (view && view->isVisible() && view->text()->interrupted())
          if (const auto function = view->text()->function())
            view->showFunction(*function);
      });
    }
    // A completed document keeps its exact instruction across tab changes.
    // Detach hidden pages while their expensive engine call finishes.
    if (event->type() == QEvent::Hide && code->text()->loading())
      code->text()->cancel(true);
  }
  return KDDockWidgets::QtWidgets::MainWindow::eventFilter(object, event);
}

MainWindow::~MainWindow() {
  plugins_->jobs().stopAll();
  // The session's plugin services read this window's views for the plugin
  // context and outlive them. View teardown releases queries, whose session
  // notifications refresh that context: it must not reach a view being
  // destroyed.
  session_.pluginServices().setDocumentProvider({});
  plugins_->setSelectionProvider({});
  delete std::exchange(pluginUi_, nullptr);
  qApp->removeEventFilter(this);
  // The startup greeting has no widget parent: it is the application's only
  // visible window until a start is chosen.
  delete quickStart_.data();
  // View teardown releases queries and moves the focus; keep the resulting
  // notifications away from this window.
  disconnect(&session_, nullptr, this, nullptr);
  disconnect(&broker_, nullptr, this, nullptr);
  disconnect(qApp, &QApplication::focusChanged, this, nullptr);
  delete focusToolbar_.data();
  focusFunctions_.clear();
  delete focusSidebar_.data();
  // Hiding can lay out child models. Their borrowed address space and the
  // other window members must still exist while that happens.
  hide();
  for (auto *dialog : findChildren<QDialog *>(Qt::FindDirectChildrenOnly))
    delete dialog;
  // Destroy every dock while its views' borrowed state is alive, including
  // closed and floating docks that are not children of this window.
  for (auto *dock : std::as_const(docks_))
    delete dock;
  docks_.clear();
  dockOrder_.clear();
  statusTimer_.stop();
  if (instance_ == this)
    instance_ = nullptr;
}

QString MainWindow::layoutPath() const {
  if (!layoutPath_.isEmpty())
    return layoutPath_;
  const auto directory =
      QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
  QDir().mkpath(directory);
  return directory + QLatin1Char('/') + LayoutFileName;
}

//===----------------------------------------------------------------------===//
// Construction
//===----------------------------------------------------------------------===//

void MainWindow::buildMenusAndToolbars() {
  menuBar_ = new QMenuBar(this);
  menuBar_->setNativeMenuBar(false);
  if (frame_) {
    titleBar_ = new TitleBar(*this, menuBar_);
    titleBar_->setCommandCenterAction(
        actions_.action(ActionId::OptionsPalette));
    setMenuWidget(titleBar_);
  } else {
    setMenuBar(menuBar_);
  }
  actions_.buildMenus(menuBar_, [this](QMenu *menu, const QString &name) {
    fillPlaceholder(menu, name);
  });
  const auto toolbars = actions_.buildToolbars(this);
  for (auto *toolbar : toolbars)
    addHistoryLists(*toolbar);
  // The navigation band spans its own row under the toolbars.
  addToolBarBreak(Qt::TopToolBarArea);
  navigationToolbar_ = new QToolBar(tr("Navigation band"), this);
  navigationToolbar_->setObjectName(QStringLiteral("toolbarNavigationBand"));
  navigationToolbar_->setMovable(true);
  navigationBand_ = new NavigationBand(session_, space_, navigationToolbar_);
  navigationToolbar_->addWidget(navigationBand_);
  addToolBar(Qt::TopToolBarArea, navigationToolbar_);
  connect(navigationBand_, &NavigationBand::navigateRequested, this,
          [this](Address address) { navigate(address); });
  connect(navigationBand_, &NavigationBand::spaceChanged, this, [this] {
    if (disassembly_)
      disassembly_->addressSpaceChanged();
    if (hex_)
      hex_->addressSpaceChanged();
    // Lists that arrived first name their rows' segments now.
    for (auto *chooser : std::as_const(choosers_))
      chooser->model().addressSpaceChanged();
    navigateInitialAddress();
    openPendingLink();
  });
  Q_UNUSED(toolbars);
}

void MainWindow::fillPlaceholder(QMenu *menu, const QString &name) {
  if (name == QLatin1String("Patch")) {
    connect(menu, &QMenu::aboutToShow, this,
            [this, menu] { preparePatchMenu(menu); });
    return;
  }
  if (name == QLatin1String("RecentFiles")) {
    recentMenu_ = menu;
    menu->setToolTipsVisible(true);
    auto *anchor = menu->addSeparator();
    anchor->setObjectName(QStringLiteral("recentAnchor"));
    connect(menu, &QMenu::aboutToShow, this, [this, menu] {
      for (auto *action : menu->actions())
        if (action->property("recent").toBool())
          menu->removeAction(action), action->deleteLater();
      const auto files =
          QSettings().value(settings::RecentFiles).toStringList();
      QAction *before = nullptr;
      for (auto *action : menu->actions())
        if (action->objectName() == QLatin1String("recentAnchor"))
          before = action;
      int index = 0;
      for (const auto &file : files) {
        // The menu interprets '&' as a mnemonic and a tab as a shortcut.
        // Elide the directory, not the filename. Only the display is shortened.
        const auto path = singleLineDisplayText(QDir::toNativeSeparators(file))
                              .replace(QLatin1Char('\t'), QLatin1Char(' '));
        auto label = menu->fontMetrics().elidedText(
            path, Qt::ElideLeft, ::neverd::limits::gui_config::kMenuLabelWidth);
        label.replace(QLatin1Char('&'), QStringLiteral("&&"));
        auto *action = new QAction(
            fileIconForName(QFileInfo(file)),
            QStringLiteral("&%1 %2").arg(index++).arg(leftToRight(label)),
            menu);
        action->setProperty("recent", true);
        action->setData(file);
        action->setStatusTip(leftToRight(path));
        action->setToolTip(Qt::convertFromPlainText(leftToRight(path)));
        connect(action, &QAction::triggered, this, [this, file] {
          if (!openElsewhere(file, false))
            openFile(file);
        });
        menu->insertAction(before, action);
      }
    });
  } else if (name == QLatin1String("Languages")) {
    auto *group = new QActionGroup(menu);
    const QString current = currentLanguage();
    for (const auto &language : languages()) {
      auto *action = menu->addAction(language.selfName);
      action->setCheckable(true);
      action->setChecked(current == language.code);
      group->addAction(action);
      const QString code = language.code;
      connect(action, &QAction::triggered, this, [this, code] {
        applyLanguage(code);
        mcp_.retranslate();
        broker_.retranslate();
      });
    }
  } else if (name == QLatin1String("ToolbarToggles")) {
    connect(menu, &QMenu::aboutToShow, this, [this, menu] {
      menu->clear();
      for (auto *toolbar : findChildren<QToolBar *>())
        menu->addAction(toolbar->toggleViewAction());
    });
  } else if (name == QLatin1String("NamedLayouts")) {
    auto *before = menu->addSeparator();
    connect(menu, &QMenu::aboutToShow, this,
            [this, menu, before] { populateWorkspaceMenu(menu, before); });
  } else if (name == QLatin1String("OpenWindows")) {
    windowsMenu_ = menu;
    connect(menu, &QMenu::aboutToShow, this, [this, menu] {
      for (auto *action : menu->actions())
        if (action->property("window").toBool())
          menu->removeAction(action), action->deleteLater();
      int index = 1;
      for (const auto &id : std::as_const(dockOrder_)) {
        auto *dock = docks_.value(id);
        if (!dock->isOpen())
          continue;
        auto *action = menu->addAction(dock->icon(), dock->title());
        action->setProperty("window", true);
        if (index <= 9)
          action->setShortcut(
              QKeySequence(QStringLiteral("Alt+%1").arg(index)));
        ++index;
        connect(action, &QAction::triggered, this, [this, dock] {
          openDock(dock);
          if (auto *widget = dock->widget())
            widget->setFocus();
        });
      }
    });
  }
}

MainWindow::Dock *MainWindow::makeDock(const QString &id, const char *title,
                                       const QString &iconName,
                                       QWidget *content) {
  auto *dock = new Dock(id);
  dock->setAcceptDrops(true);
  if (title) {
    dockTitles_.insert(id, title);
    dock->setTitle(tr(title));
  }
  dock->setIcon(icon(iconName));
  dock->setWidget(content);
  actions_.attachWindowShortcuts(dock);
  docks_.insert(id, dock);
  dockOrder_.append(id);
  return dock;
}

KDDockWidgets::Core::DockWidget *MainWindow::createDock(const QString &name) {
  if (!instance_)
    return nullptr;
  auto *dock = instance_->dockNamed(name);
  return dock ? dock->dockWidget() : nullptr;
}

MainWindow::Dock *MainWindow::dockNamed(const QString &name) {
  if (auto *existing = docks_.value(name))
    return existing;
  if (name.startsWith(QLatin1String("disassembly-")))
    return disassemblyDock(name);
  for (const auto &prefix :
       {QStringLiteral("pseudocode-"), QStringLiteral("ir-")})
    if (name.startsWith(prefix)) {
      const auto suffix = name.mid(prefix.size());
      bool valid = false;
      const int number = suffix.toInt(&valid);
      if (suffix != QLatin1String("a") &&
          (!valid || number < 1 || QString::number(number) != suffix))
        return nullptr;
      return codeDock(name, prefix == QLatin1String("pseudocode-")
                                ? CodeView::pseudocodeRepresentation()
                                : QStringLiteral("med"));
    }
  if (name == QLatin1String(ExtensionsDock)) {
    extensions_ = new ExtensionsView(session_);
    extensions_->setLocationProvider([this] { return currentAddress(); });
    return makeDock(name, QT_TR_NOOP("Analysis queries"),
                    QStringLiteral("search_text"), extensions_);
  }
  if (name == QLatin1String(LocalTypesDock)) {
    localTypes_ = new LocalTypesView(session_);
    return makeDock(name, QT_TR_NOOP("Local Types"),
                    QStringLiteral("local_types"), localTypes_);
  }
  if (name == QLatin1String(TypeLibrariesDock)) {
    typeLibraries_ = new TypeLibrariesView(session_);
    return makeDock(name, QT_TR_NOOP("Type Libraries"),
                    QStringLiteral("type_libraries"), typeLibraries_);
  }
  if (name == QLatin1String(PathfinderDock)) {
    pathfinder_ = new PathfinderView(session_, space_);
    connect(pathfinder_, &PathfinderView::activated, this,
            [this](Address address) { navigate(address); });
    // A desktop restored with the project shows the project's path.
    if (session_.loaded())
      pathfinder_->restoreState(pathfinderState_);
    return makeDock(name, QT_TR_NOOP("Pathfinder"),
                    QStringLiteral("pathfinder"), pathfinder_);
  }
  for (int kind = 0; kind < int(ChooserKind::Count); ++kind)
    if (name == chooserDockId(ChooserKind(kind)))
      return chooserDock(ChooserKind(kind));
  auto *review = makeReviewDock(name);
  if (review) {
    // Wait until the new current tab and the old one agree. Switching
    // directly between reviews must not reopen and close the side panes.
    for (auto changed : {&Dock::isCurrentTabChanged, &Dock::isOpenChanged,
                         &Dock::isFloatingChanged})
      connect(review, changed, this, &MainWindow::fitReviewSpace,
              Qt::QueuedConnection);
  }
  return review;
}

bool MainWindow::isToolPane(const QWidget *view) const {
  return view == functions_ || view == output_ || view == overview_ ||
         view == choosers_.value(int(ChooserKind::SearchResults));
}

MainWindow::Dock *MainWindow::subviewAnchor() const {
  auto *listing = dockForView(disassembly_);
  if (listing && listing->isOpen() &&
      (listing->QWidget::window() == this || !focusLayout_.isEmpty()))
    return listing;

  // View-A can be closed or detached. Prefer another embedded listing,
  // then the largest remaining document group (normally Hex / Imports /
  // Exports). Don't stack new rows under Output or fill a tool pane.
  Dock *best = nullptr;
  const auto area = [](QWidget *view) {
    return view->width() * view->height();
  };
  for (const auto &id : dockOrder_) {
    auto *dock = docks_.value(id);
    if (!dock->isOpen() || dock->QWidget::window() != this)
      continue;
    auto *view = dock->widget();
    if (qobject_cast<DisassemblyView *>(view))
      return dock;
    if (!view->isVisible() || isToolPane(view))
      continue;
    if (!best || area(view) > area(best->widget()))
      best = dock;
  }
  return best;
}

void MainWindow::rememberDesktopPositions() {
  restoredDocks_.clear();
  for (auto *dock : std::as_const(docks_))
    if (dock->dockWidget()->wasRestored())
      restoredDocks_.insert(dock);
}

void MainWindow::openSubview(Dock *dock) {
  // Older desktops put subviews below the listing, even leaving a slot
  // there for a closed tab. Reuse the view, not that slot, on the first
  // explicit Open subview command. Windows merely activates a pane.
  if (restoredDocks_.remove(dock) &&
      (!dock->isOpen() || dock->QWidget::window() == this)) {
    if (auto *anchor = subviewAnchor(); anchor &&
                                        anchor->QWidget::window() == this &&
                                        anchor->group() != dock->group())
      anchor->addDockWidgetAsTab(dock);
  }
  openDock(dock);
}

void MainWindow::addSubview(Dock *dock, InitialOption option) {
  if (auto *anchor = subviewAnchor()) {
    anchor->addDockWidgetAsTab(dock, option);
    return;
  }

  // No document tabs remain. Only the closed listing can restore its
  // KDDockWidgets placeholder, including the sidebar / Output proportions.
  // Swap in the requested view before returning to the event loop.
  auto *listing = docks_.value(DisassemblyDock);
  if (listing != dock && !listing->isOpen() &&
      listing->dockWidget()->hasPreviousDockedLocation() &&
      listing->dockWidget()->setFloating(false)) {
    listing->addDockWidgetAsTab(dock);
    listing->forceClose();
    return;
  }
  if (auto *functions = docks_.value(FunctionsDock);
      functions->isOpen() && functions->QWidget::window() == this)
    addDockWidget(dock, KDDockWidgets::Location_OnRight, functions);
  else
    addDockWidget(dock, KDDockWidgets::Location_OnTop);
}

void MainWindow::openDock(Dock *dock, KDDockWidgets::Location edge,
                          InitialOption option) {
  if (!dock)
    return;
  if (!dock->isOpen()) {
    // Give a saved split or tab priority, including after a pane floated.
    dock->setFloating(false);
    if (dock->QWidget::window() != this) {
      if (edge == KDDockWidgets::Location_None) {
        addSubview(dock, option);
      } else {
        // Results and source must stay visible together. Split only the
        // document column, not the entire desktop below Output.
        Dock *relative = nullptr;
        if (edge == KDDockWidgets::Location_OnRight)
          relative = dockForView(disassembly_);
        else if (dock->widget() ==
                 choosers_.value(int(ChooserKind::SearchResults)))
          relative = subviewAnchor();
        if (relative &&
            (!relative->isOpen() || relative->QWidget::window() != this))
          relative = nullptr;
        if (relative && edge == KDDockWidgets::Location_OnBottom) {
          // Give the listing twice the space of the matches when possible.
          const int resultsHeight = std::clamp(
              relative->height() / 3, MinimumOutputHeight, MaximumOutputHeight);
          option = InitialOption(QSize(0, resultsHeight));
        }
        addDockWidget(dock, edge, relative, option);
      }
    }
  }
  dock->open();
  if (!option.preservesCurrentTab())
    dock->raise();
}

void MainWindow::revealReviewDock(Dock *dock) {
  leaveFocusMode();
  openDock(dock);
  fitReviewSpace();
  // Selecting the current tab doesn't activate its window. The command
  // can come from a comparison detail window or the other side of a split.
  auto *content = dock->widget();
  auto *owner = raiseWorkbenchWindow(content->window());
  auto *last = content->focusWidget();
  if (!last || last->window() != owner || !last->isEnabled() ||
      !last->isVisibleTo(content))
    last = content;
  last->setFocus(Qt::OtherFocusReason);
}

void MainWindow::fitReviewSpace() {
  // A review opened from Quick Start has no native program to navigate.
  // Use the whole document area. Never disturb a loaded program, a
  // detached tool or a pane grouped with other tabs by the user.
  const auto here = [this](QWidget *page) {
    return page && page->window() == this && page->isVisibleTo(this);
  };
  if (!isVisible() || session_.loaded() || hasBytecode() ||
      !reviewInWorkbench()) {
    restoreReviewSpace();
    return;
  }
  if (reviewSpace_)
    return;
  auto &space = reviewSpace_.emplace();
  space.band = here(navigationToolbar_);
  if (space.band)
    navigationToolbar_->hide();
  for (auto *dock : {docks_.value(FunctionsDock), docks_.value(OutputDock)})
    if (here(dock->widget()) && dock->group() &&
        dock->group()->dockWidgetCount() == 1) {
      space.panes.append(dock);
      dock->forceClose();
    }
}

void MainWindow::restoreReviewSpace() {
  if (!reviewSpace_)
    return;
  // KDDockWidgets keeps the old split positions, including custom sizes.
  // Reopen only what we parked, not what the user had already closed.
  if (reviewSpace_->band)
    navigationToolbar_->show();
  for (auto *dock : reviewSpace_->panes)
    if (!dock->isOpen())
      openDock(dock,
               dock->widget() == functions_ ? KDDockWidgets::Location_OnLeft
                                            : KDDockWidgets::Location_OnBottom,
               KDDockWidgets::InitialVisibilityOption::PreserveCurrentTab);
  reviewSpace_.reset();
}

void MainWindow::buildDocks() {
  disassembly_ = new DisassemblyView(session_, space_);
  primaryDisassembly_ = disassembly_;
  disassembly_->setSyncName(tr("Hex View-1"));
  actions_.attachViewShortcuts(disassembly_);
  makeDock(DisassemblyDock, QT_TR_NOOP("NeverD View-A"),
           QStringLiteral("text_view"), disassembly_);

  functions_ = new ChooserView(session_, space_, ChooserKind::Functions);
  functions_->table()->setObjectName(QStringLiteral("functionsList"));
  choosers_.insert(int(ChooserKind::Functions), functions_);
  makeDock(FunctionsDock, QT_TR_NOOP("Functions"), QStringLiteral("functions"),
           functions_);

  hex_ = new HexView(session_, space_);
  makeDock(HexDock, QT_TR_NOOP("Hex View-1"), QStringLiteral("hex"), hex_);

  output_ = new OutputWindow(session_);
  makeDock(OutputDock, QT_TR_NOOP("Output"), QStringLiteral("output"), output_);
  output_->setLocationProvider([this] { return currentAddress(); });

  overview_ = new GraphOverview;
  overview_->setGraph(disassembly_->graph());
  makeDock(OverviewDock, QT_TR_NOOP("Graph overview"),
           QStringLiteral("graph_overview"), overview_);

  for (const auto kind : {ChooserKind::Imports, ChooserKind::Exports})
    chooserDock(kind);

  connectFunctions(functions_);
  connectDisassembly(disassembly_);
  connect(hex_, &HexView::locationChanged, this, [this](Address address) {
    hexFollower_ = disassembly_;
    disassembly_->navigate(address, false);
  });
  connect(&session_, &Session::unloaded, this,
          [this] { hexFollower_.clear(); });
  hex_->setExportAction(actions_.action(ActionId::EditExportData));
  connect(output_, &OutputWindow::navigateRequested, this,
          [this](Address address) { jump(address); });
  // The output window and dialogs act on the last analysis view used.
  connect(
      qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        for (auto it = docks_.cbegin(); it != docks_.cend(); ++it)
          if (*it && (*it)->isAncestorOf(now)) {
            // Choosers and auxiliary windows keep the analysis context.
            if (auto *view = qobject_cast<CodeView *>((*it)->widget())) {
              lastCodeView_ = view;
              tabCodeView_ = view;
            } else if (auto *view =
                           qobject_cast<DisassemblyView *>((*it)->widget())) {
              disassembly_ = view;
              overview_->setGraph(view->graph());
              lastCodeView_.clear();
            } else if (it.key() == QLatin1String(HexDock))
              lastCodeView_.clear();
            if (it.key() != QLatin1String(OutputDock))
              hexActive_ = it.key() == QLatin1String(HexDock);
            if (!hexActive_)
              hexFollower_.clear();
            // An edit carries the lines of the listing the user works in,
            // which is that of the last analysis view used where it is a
            // disassembly.
            for (const auto &other : std::as_const(docks_))
              if (other)
                if (auto *assembly =
                        qobject_cast<DisassemblyView *>(other->widget()))
                  assembly->listing()->setWorkedIn(assembly == disassembly_ &&
                                                   !lastCodeView_ &&
                                                   !hexActive_);
            // What the commands act on follows the view: a pseudocode
            // window converts a parameter, the disassembly an operand.
            updateActions();
            return;
          }
      });
  connect(output_, &OutputWindow::commandRequested, this,
          &MainWindow::runCommand);
  connect(&session_, &Session::message, output_, &OutputWindow::append);

  // Restores create on-demand windows by name.
  KDDockWidgets::Config::self().setDockWidgetFactoryFunc(
      &MainWindow::createDock);
  connect(disassembly_->listing(), &ListingView::contentPainted, this,
          &MainWindow::firstContentPainted);
}

void MainWindow::connectDisassembly(DisassemblyView *view) {
  connect(view->listing(), &ListingView::jumpSettled, this, [this, view] {
    if (hexFollower_ == view)
      hexFollower_.clear();
  });
  connect(view, &DisassemblyView::locationChanged, this,
          [this, view](Address address) {
            if (view == disassembly_)
              synchronize(address, view);
          });
  connect(view, &DisassemblyView::navigateRequested, this,
          [this, view](Address address) {
            disassembly_ = view;
            overview_->setGraph(view->graph());
            navigate(address);
          });
  connect(view, &DisassemblyView::contextMenuRequested, this,
          [this, view](const QPoint &point) {
            disassembly_ = view;
            overview_->setGraph(view->graph());
            contextMenu(point);
          });
  connect(view, &DisassemblyView::historyChanged, this, [this, view] {
    if (view != disassembly_)
      return;
    if (!codeHistoryNavigation_)
      ++codeNavigationSerial_;
    initialAddress_.reset();
    restoreGraph_ = false;
    updateActions();
  });
  connect(view, &DisassemblyView::graphModeChanged, this,
          [this, view](bool graph) {
            if (graph && view == disassembly_)
              showOverview();
          });
  connect(view->graph(), &GraphView::statusChanged, this, [this, view] {
    // The graph's initial cursor arrives after focus and mode changed.
    if (view == disassembly_ && view->graphMode())
      updateActions();
  });
}

void MainWindow::connectFunctions(ChooserView *view) {
  const auto activate = [this, view](Address address) {
    if (view == focusFunctions_ && pseudocode_ && pseudocode_->isVisible())
      lastCodeView_ = pseudocode_;
    activateFunction(address);
  };
  connect(view, &ChooserView::activated, this, activate);
  if (view == focusFunctions_)
    connect(view->table(), &QTreeView::clicked, this,
            [view, activate](const QModelIndex &index) {
              if (const auto address = view->model().addressAt(index.row()))
                activate(*address);
            });
  connect(view, &ChooserView::commandRequested, this,
          [this](ChooserCommand command, Address entry) {
            if (command == ChooserCommand::Edit)
              editFunction(entry);
          });
  view->table()->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(
      view->table(), &QWidget::customContextMenuRequested, this,
      [this, view](const QPoint &position) { functionsMenu(view, position); });
}

MainWindow::Dock *MainWindow::disassemblyDock(const QString &id) {
  if (auto *dock = docks_.value(id))
    return dock;
  bool valid = false;
  const int number =
      id.mid(QStringLiteral("disassembly-").size()).toInt(&valid);
  if (!id.startsWith(QLatin1String("disassembly-")) || !valid || number < 1 ||
      number > 64)
    return nullptr;
  auto *view = new DisassemblyView(session_, space_);
  view->setSyncName(tr("Hex View-1"));
  actions_.attachViewShortcuts(view);
  connectDisassembly(view);
  auto *dock = makeDock(id, nullptr, QStringLiteral("text_view"), view);
  connect(dock, &Dock::isOpenChanged, this, [this, view](bool open) {
    if (!open && disassembly_ == view) {
      disassembly_ = primaryDisassembly_;
      overview_->setGraph(disassembly_->graph());
      updateActions();
    }
  });
  dock->setTitle(tr("NeverD View-%1")
                     .arg(number < 26 ? QString(QChar('A' + number))
                                      : QString::number(number + 1)));
  return dock;
}

void MainWindow::jumpNewWindow(Address target) {
  int number = 1;
  while (docks_.contains(QStringLiteral("disassembly-%1").arg(number)))
    ++number;
  auto *dock = disassemblyDock(QStringLiteral("disassembly-%1").arg(number));
  if (!dock) {
    output_->append(tr("Cannot open more disassembly views."), 1);
    return;
  }
  auto *view = qobject_cast<DisassemblyView *>(dock->widget());
  openDock(dock, KDDockWidgets::Location_OnRight);
  disassembly_ = view;
  overview_->setGraph(view->graph());
  view->navigate(target);
  view->focusContent();
}

MainWindow::Dock *MainWindow::chooserDock(ChooserKind kind) {
  const QString id = chooserDockId(kind);
  if (auto *dock = docks_.value(id))
    return dock;
  auto *view = new ChooserView(session_, space_, kind);
  choosers_.insert(int(kind), view);
  if (kind == ChooserKind::PatchedBytes)
    connectPatchedBytes(view);
  if (kind == ChooserKind::Bookmarks)
    view->offerFirstBookmark(actions_.action(ActionId::EditBookmark));
  connect(view, &ChooserView::activated, this,
          [this](Address address) { navigate(address); });
  auto *dock = makeDock(id, nullptr, view->model().iconName(), view);
  dock->setTitle(view->model().title());
  if (kind == ChooserKind::Imports || kind == ChooserKind::Exports ||
      kind == ChooserKind::Strings || kind == ChooserKind::StringReferences) {
    // The default and restored layouts create hidden tabs. Request their
    // inventories when first shown, including a restored current tab.
    const auto updateVisibility = [dock, view] {
      view->model().setPageVisible(dock->isOpen() &&
                                   dock->dockWidget()->isCurrentTab());
    };
    updateVisibility();
    connect(dock, &Dock::isCurrentTabChanged, view, updateVisibility,
            Qt::QueuedConnection);
    connect(dock, &Dock::isOpenChanged, view, updateVisibility,
            Qt::QueuedConnection);
  }
  if (session_.loaded())
    view->model().reload();
  return dock;
}

CodeView *MainWindow::codeView(const QString &representation, bool newWindow) {
  const bool c = CodeView::isSource(representation);
  QString id = c ? PseudocodeDock : RepresentationDock;
  if (newWindow) {
    // Closed windows can be reused; an open window keeps its own function,
    // even when the new request decompiles that same function again.
    const QString prefix =
        c ? QStringLiteral("pseudocode-") : QStringLiteral("ir-");
    int number = 1;
    while (auto *dock = docks_.value(id)) {
      if (!dock->isOpen())
        break;
      id = prefix + QString::number(number++);
    }
  }
  return static_cast<CodeView *>(codeDock(id, representation)->widget());
}

MainWindow::Dock *MainWindow::codeDock(const QString &id,
                                       const QString &representation) {
  if (auto *dock = docks_.value(id))
    return dock;
  auto *view = new CodeView(session_, representation);
  actions_.attachViewShortcuts(view);
  auto *dock =
      makeDock(id, nullptr, CodeView::iconNameOf(representation), view);
  codeDocks_.append(dock);
  retitleCodeDocks();
  connect(view, &CodeView::representationChanged, this,
          &MainWindow::retitleCodeDocks);
  connect(view, &CodeView::languageChanged, this,
          &MainWindow::retitleCodeDocks);
  connect(view->text(), &CodeText::addressSelected, this,
          [this](Address, bool mapped) {
            if (!mapped)
              output_->append(
                  tr("This instruction has no source-line address mapping."),
                  1);
          });
  // A click or key that moves the code's cursor takes the disassembly to the
  // row's instruction, as Hex-Rays' synchronized views do, leaving the focus
  // and the jump history alone; Tab also moves the focus there.
  connect(view->text(), &CodeText::locationChanged, this,
          [this, view](Address address) {
            if (synchronizeCode_ && view->text()->hasFocus())
              disassembly_->navigate(address, false);
          });
  connect(view->text(), &CodeText::nameActivated, this,
          [this, view](const QString &name) { activateCodeName(view, name); });
  // A goto label's block shows in the disassembly, whose history keeps the
  // goto's place for Back, while the code goes to the label.
  connect(view->text(), &CodeText::labelActivated, this,
          [this, view](Address address) {
            ++codeNavigationSerial_;
            if (const auto function = view->text()->function())
              navigateCodeFunction(view, address, *function,
                                   view->text()->currentAddress());
          });
  // Data shows in the disassembly, as an import's name does.
  connect(view->text(), &CodeText::objectActivated, this,
          [this](Address address) { jump(address); });
  connect(view->text(), &CodeText::contextMenuRequested, this,
          &MainWindow::contextMenu);
  connect(view->text(), &CodeText::cursorChanged, this,
          &MainWindow::updateActions);
  connect(view->text(), &CodeText::statusChanged, this,
          &MainWindow::updateActions);
  if (id == QLatin1String(PseudocodeDock))
    pseudocode_ = view;
  return dock;
}

void MainWindow::retitleCodeDocks() {
  // Windows showing the same representation take letters in creation order.
  QHash<QString, int> counts;
  for (auto *dock : std::as_const(codeDocks_)) {
    auto *code = static_cast<CodeView *>(dock->widget());
    const QString title = CodeView::titleOf(code->representation());
    const int number = counts[title]++;
    const QString name = title + QLatin1Char('-') +
                         (number < 26 ? QString(QChar('A' + number))
                                      : QString::number(number + 1));
    dock->setIcon(icon(CodeView::iconNameOf(code->representation())));
    // Pseudocode in the function's own language says which it chose.
    const QString language = code->chosenLanguage();
    dock->setTitle(language.isEmpty() ? name
                                      : name + QStringLiteral(" (") + language +
                                            QLatin1Char(')'));
  }
}

void MainWindow::initializeLayout() {
  if (std::exchange(layoutInitialized_, true))
    return;
  if (!loadDesktop(*this, layoutPath(), DesktopFrame::Keep))
    applyDefaultLayout();
  else
    rememberDesktopPositions();
  // Query and generated views reopen through an explicit analysis command.
  closeTransientDocks();
  // A layout saved on a large display can leave the functions pane wider
  // than a 1024-wide screen can spare, clipping the disassembly beside it.
  if (width() <= 1100)
    if (auto *functions = docks_.value(FunctionsDock);
        functions && functions->isOpen() &&
        functions->dockWidget()->sizeInLayout().width() > width() / 4)
      sizeFunctionPane(functions, width());
}

void MainWindow::applyDefaultLayout() {
  auto *disassembly = docks_.value(DisassemblyDock);
  addDockWidget(disassembly, KDDockWidgets::Location_OnTop);
  addDockWidget(
      docks_.value(FunctionsDock), KDDockWidgets::Location_OnLeft, nullptr,
      InitialOption(
          QSize(::neverd::limits::gui_config::kMainWindowFunctionsWidth, 0)));
  disassembly->addDockWidgetAsTab(docks_.value(HexDock));
  disassembly->addDockWidgetAsTab(
      docks_.value(chooserDockId(ChooserKind::Imports)));
  disassembly->addDockWidgetAsTab(
      docks_.value(chooserDockId(ChooserKind::Exports)));
  disassembly->setAsCurrentTab();
  addDockWidget(docks_.value(OutputDock), KDDockWidgets::Location_OnBottom,
                nullptr,
                InitialOption(QSize(
                    0, ::neverd::limits::gui_config::kMainWindowOutputHeight)));
  defaultSizesPending_ = true;
  if (isVisible())
    applyDefaultSizes();
}

void MainWindow::applyDefaultSizes() {
  defaultSizesPending_ = false;
  if (auto *functions = docks_.value(FunctionsDock); functions->isOpen())
    sizeFunctionPane(functions, width());
  if (auto *output = docks_.value(OutputDock); output->isOpen()) {
    const int target = std::clamp(int(height() * OutputShare),
                                  MinimumOutputHeight, MaximumOutputHeight);
    const int current = output->dockWidget()->sizeInLayout().height();
    output->dockWidget()->resizeInLayout(0, target - current, 0, 0);
  }
}

void MainWindow::showEvent(QShowEvent *event) {
  KDDockWidgets::QtWidgets::MainWindow::showEvent(event);
  if (defaultSizesPending_)
    applyDefaultSizes();
  maybeCheckUpdatesAtStartup();
}

void MainWindow::showOverview() {
  auto *dock = docks_.value(OverviewDock);
  if (dock->isOpen())
    return;
  // Under the functions window, as in the classic graph layout.
  auto *functions = docks_.value(FunctionsDock);
  if (functions->isOpen() && functions->QWidget::window() == this)
    addDockWidget(
        dock, KDDockWidgets::Location_OnBottom, functions,
        InitialOption(
            QSize(0, ::neverd::limits::gui_config::kMainWindowOverviewHeight)));
  else
    addDockWidget(
        dock, KDDockWidgets::Location_OnLeft, nullptr,
        InitialOption(
            QSize(::neverd::limits::gui_config::kMainWindowFunctionsWidth,
                  ::neverd::limits::gui_config::kMainWindowOverviewHeight)));
  openDock(dock, KDDockWidgets::Location_OnBottom);
}

// Keep each icon with its text when QStatusBar shows a temporary message.
// Only the permanent file summary gives up width. Its full text stays in the
// label for accessibility, even when only the two ends fit on screen.
class MainWindow::StatusLabel final : public QLabel {
public:
  enum class Role { Direction, Disk, File };

  StatusLabel(QStatusBar *bar, Role role) : QLabel(bar), role_(role) {
    setTextFormat(Qt::PlainText);
    switch (role_) {
    case Role::Direction: {
      setObjectName(QStringLiteral("searchDirectionStatus"));
      // Emphasize the current mode without pinning the UI size or family.
      QFont active;
      active.setWeight(std::max(font().weight(), QFont::Medium));
      setFont(active);
      break;
    }
    case Role::Disk:
      setObjectName(QStringLiteral("diskStatus"));
      setProperty("statusLine", true);
      glyph_ = rowIcon(QStringLiteral("drive"));
      break;
    case Role::File:
      setObjectName(QStringLiteral("fileStatus"));
      glyph_ = rowIcon(QStringLiteral("bytes"));
      break;
    }
  }

  void setFile(const QString &summary, const QString &path) {
    // Opening a different file with the same format must refresh the path.
    // Query replies also update this bar; build the tooltip only on change.
    if (text() == summary && file_ == path)
      return;
    file_ = path;
    setText(summary);
    setToolTip(summary.isEmpty()
                   ? QString()
                   : Qt::convertFromPlainText(summary + '\n' +
                                              QDir::toNativeSeparators(path)));
  }

  void setDirection(bool down) {
    const auto caption = down ? MainWindow::tr("Down") : MainWindow::tr("Up");
    if (text() == caption)
      return;
    glyph_ = rowIcon(down ? QStringLiteral("down") : QStringLiteral("up"));
    setText(caption);
  }

  QSize sizeHint() const override {
    auto size = QLabel::sizeHint();
    size.setWidth(text().isEmpty() ? 0
                                   : size.width() + leadingInset() + IconRoom);
    return size;
  }

  QSize minimumSizeHint() const override {
    auto size = QLabel::minimumSizeHint();
    size.setWidth(role_ == Role::File || text().isEmpty()
                      ? 0
                      : size.width() + leadingInset() + IconRoom);
    return size;
  }

protected:
  void paintEvent(QPaintEvent *) override {
    auto room = contentsRect();
    if (text().isEmpty() || room.isEmpty())
      return;
    QPainter painter(this);
    const auto visual = [this](const QRect &area) {
      return QStyle::visualRect(layoutDirection(), rect(), area);
    };
    if (role_ == Role::Disk) {
      // The divider leaves with the disk label during a temporary message.
      const int inset = room.height() / 4;
      const QRect rule(0, room.top() + inset, 1, room.height() - 2 * inset);
      fillDeviceLine(painter, visual(rule), Qt::Vertical,
                     Theme::instance().chrome("Separator"));
    }
    // Keep the summary against the trailing edge as it sheds its glyph,
    // then its middle. At large type the glyphs stay square.
    const bool showGlyph = role_ != Role::File || width() >= sizeHint().width();
    if (showGlyph) {
      const int side = std::min(IconSize, room.height());
      const QRect symbol(room.left() + leadingInset() + (IconSize - side) / 2,
                         room.top() + (room.height() - side) / 2, side, side);
      glyph_.paint(&painter, visual(symbol));
      room.setLeft(room.left() + leadingInset() + IconRoom);
    }
    const auto caption =
        fontMetrics().elidedText(text(), Qt::ElideMiddle, room.width());
    const auto alignment = QStyle::visualAlignment(
        layoutDirection(), showGlyph ? Qt::AlignLeading : Qt::AlignTrailing);
    style()->drawItemText(&painter, visual(room),
                          alignment | Qt::AlignVCenter | Qt::TextSingleLine,
                          palette(), isEnabled(), caption, foregroundRole());
  }

private:
  // Balance the status bar's inter-item gap across the divider.
  int leadingInset() const { return role_ == Role::Disk ? IconGap : 0; }

  static constexpr int IconSize =
      ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
  static constexpr int IconGap = ::neverd::limits::gui_config::kStatusGlyphGap;
  static constexpr int IconRoom = IconSize + IconGap;
  QIcon glyph_;
  QString file_;
  Role role_;
};

void MainWindow::buildStatusBar() {
  auto *bar = statusBar();
  // The window manager resizes the window from its edges.
  bar->setSizeGripEnabled(false);
  progress_ = new AnalysisProgress(this);
  analysisIndicator_ = new AnalysisIndicator(*progress_, bar);
  directionLabel_ = new StatusLabel(bar, StatusLabel::Role::Direction);
  diskLabel_ = new StatusLabel(bar, StatusLabel::Role::Disk);
  fileLabel_ = new StatusLabel(bar, StatusLabel::Role::File);
  // Unlike the adjacent status labels this is an action. Use a real button
  // so keyboard activation and cancelling a press behave like other tools.
  updateButton_ = new QToolButton(bar);
  updateButton_->setObjectName(QStringLiteral("updateStatus"));
  updateButton_->setAutoRaise(true);
  updateButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  constexpr int side =
      ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
  updateButton_->setIconSize(QSize(side, side));
  updateButton_->setIcon(rowIcon(QStringLiteral("sync")));
  updateButton_->setCursor(Qt::PointingHandCursor);
  updateButton_->setFocusPolicy(Qt::TabFocus);
  keepTranslated(*updateButton_,
                 [this] { updateButton_->setText(tr("Update available")); });
  updateButton_->hide();
  connect(updateButton_, &QToolButton::clicked, this,
          [this] { showCheckUpdates(true); });
  analysisIndicator_->setIdleToolTip(
      tr("Background analysis: references and labels are indexed while you "
         "browse"));
  bar->addWidget(analysisIndicator_);
  applyIndicator();
  // Instead of a modal wait, the empty workbench shows the open over its
  // main view, and the output keeps when the initial analysis finished.
  loadCard_ = new LoadProgressCard(*progress_, *this);
  loadCard_->setAnchor(primaryDisassembly_);
  connect(progress_, &AnalysisProgress::finished, output_,
          [this](const QString &text) { output_->append(text, 0); });
  bar->addWidget(directionLabel_);
  bar->addWidget(diskLabel_);
  bar->addPermanentWidget(updateButton_);
  bar->addPermanentWidget(fileLabel_);
}

//===----------------------------------------------------------------------===//
// Session wiring
//===----------------------------------------------------------------------===//

void MainWindow::connectSession() {
  // Admitting a set of view reads changes pending state once per subscriber.
  // Refresh command availability once after that event turn has settled.
  auto *actionRefresh = new QTimer(this);
  actionRefresh->setSingleShot(true);
  actionRefresh->setInterval(0);
  connect(actionRefresh, &QTimer::timeout, this, &MainWindow::updateActions);

  connect(&session_, &Session::bytecodeOpened, this, &MainWindow::showBytecode);
  connect(&session_, &Session::opened, this, [this] {
    restoreReviewSpace();
    updateObjectInspector(true);
    closeBytecode();
    pseudocodeAfterJump_.reset();
    disassembly_ = primaryDisassembly_;
    overview_->setGraph(disassembly_->graph());
    closeTransientDocks();
    space_.clear();
    disassembly_->setGraphMode(false);
    for (auto *chooser : std::as_const(choosers_))
      chooser->model().reload();
    restoreProjectState();
    // A database also carries a desktop. Restore its arrangement, but keep
    // transient analysis views closed for each newly opened project.
    closeTransientDocks();
    updateTitle();
    updateActions();
    disassembly_->focusContent();
    openPendingLink();
    if (QSettings().value(settings::AutoSignatures).toBool()) {
      const auto tree = Session::bundledSignatureTree();
      if (!QFileInfo(tree).isDir())
        signatureLibrary_->offerDownload(tree);
    }
    // Scripted command lines run once the opening state has settled.
    if (!pendingCommands_.isEmpty())
      QTimer::singleShot(
          0, this, [this, commands = std::exchange(pendingCommands_, {})] {
            for (const auto &command : commands)
              output_->run(command);
          });
  });
  // What waited for a file that did not open is not for the next one. A link
  // waiting with a program open waits for that program's addresses.
  connect(&session_, &Session::openFailed, this, [this] {
    if (!session_.lastError().isEmpty())
      if (auto *output = docks_.value(OutputDock)) {
        if (!output->isOpen())
          openDock(output, KDDockWidgets::Location_OnBottom);
        output->setAsCurrentTab();
      }
    updateObjectInspector();
    pendingCommands_.clear();
    if (!session_.loaded())
      pendingLink_.reset();
  });
  session_.setStateProvider([this] { return projectState(); });
  connect(&session_, &Session::unloaded, this, [this] {
    updateObjectInspector();
    pseudocodeAfterJump_.reset();
    closeTransientDocks();
    ++searchSerial_;
    searchSubscription_ = 0;
    lastTextSearch_.clear();
    lastByteSearch_.clear();
    lastImmediateSearch_.clear();
    showBookmarks({});
    updateTitle();
    updateActions();
  });
  connect(&session_, &Session::stateChanged, this, [this, actionRefresh] {
    actionRefresh->start();
    updateStatusBar();
  });
  connect(&session_, &Session::backgroundChanged, this,
          &MainWindow::updateStatusBar);
  connect(&session_, &Session::loadProgress, progress_,
          &AnalysisProgress::loadProgress);
  connect(&session_, &Session::databaseSaved, this, &MainWindow::updateTitle);
  connect(&session_, &Session::historyChanged, this,
          &MainWindow::updateActions);
  connect(&session_, &Session::transitionRequested, this,
          [this](const QString &action) {
            const auto choice = QMessageBox::question(
                commandWindow(), tr("Unsaved changes"),
                session_.databaseOutOfDate()
                    ? tr("%1 lacks the latest changes. Save them into it "
                         "before continuing?")
                          .arg(QFileInfo(session_.databasePath()).fileName())
                    : tr("Comments were changed. Save them before "
                         "continuing?"),
                QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                QMessageBox::Save);
            session_.resolveTransition(
                choice == QMessageBox::Save      ? QStringLiteral("save")
                : choice == QMessageBox::Discard ? QStringLiteral("discard")
                                                 : QStringLiteral("cancel"));
            if (choice == QMessageBox::Cancel)
              pendingUpdatePackage_.clear();
            Q_UNUSED(action);
          });
  connect(&session_, &Session::databaseConflict, this,
          [this](const QString &path) {
            const auto choice = QMessageBox::warning(
                commandWindow(), tr("Database changed"),
                tr("%1 changed after this workbench opened it, perhaps in "
                   "another NeverD. Replace what it holds now with this "
                   "workbench's project?")
                    .arg(QFileInfo(path).fileName()),
                QMessageBox::Save | QMessageBox::Cancel, QMessageBox::Cancel);
            session_.resolveDatabaseConflict(path, choice == QMessageBox::Save);
          });
  // Bookmarks a pull or another tool changed show as the file has them.
  connect(&session_, &Session::projectFileChanged, this,
          [this](const QString &suffix) {
            if (suffix != QLatin1String(ProjectDatabase::BookmarksSuffix))
              return;
            const auto file = ProjectDatabase::readProjectFile(
                session_.filePath(), ProjectDatabase::BookmarksSuffix);
            const auto rows = ProjectDatabase::bookmarkRows(
                file ? file->array() : QJsonArray());
            if (rows != bookmarks_)
              showBookmarks(rows);
          });
  // Discard can approve synchronously from the close event's save prompt.
  // QWidget ignores reentrant close(), so finish closing on the next turn.
  connect(
      &session_, &Session::quitApproved, this,
      [this] {
        quitting_ = true;
        close();
      },
      Qt::QueuedConnection);
  connect(&session_, &Session::selectionChanged, this,
          [this](const QJsonObject &selection) {
            broker_.setWorkerCapabilities(session_.workerCapabilities());
            broker_.setSelection(selection);
          });
  connect(&broker_, &GuiSessionBroker::queryRequested, &session_,
          &Session::externalQuery);
  connect(&session_, &Session::externalResponse, &broker_,
          &GuiSessionBroker::reply);
  connect(&broker_, &GuiSessionBroker::navigationRequested, this,
          [this](const QString &address, bool) {
            if (const auto parsed = parseAddress(address))
              navigate(*parsed);
          });
}

//===----------------------------------------------------------------------===//
// Location
//===----------------------------------------------------------------------===//

std::optional<Address> MainWindow::currentAddress() const {
  return disassembly_ ? disassembly_->currentItem() : std::nullopt;
}

ChooserView *MainWindow::focusedChooser() const {
  for (auto *widget = commandFocusWidget(); widget;
       widget = widget->parentWidget())
    if (auto *view = qobject_cast<ChooserView *>(widget))
      return view;
  return nullptr;
}

CodeView *MainWindow::focusedCodeView() const {
  for (auto *widget = commandFocusWidget(); widget;
       widget = widget->parentWidget())
    if (auto *view = qobject_cast<CodeView *>(widget))
      return view;
  return nullptr;
}

std::optional<Address> MainWindow::currentFunction() const {
  return disassembly_ ? disassembly_->currentFunction() : std::nullopt;
}

std::optional<Address> MainWindow::commandFunction() const {
  if (const CodeView *code = focusedCodeView())
    return code->text()->function();
  return currentFunction();
}

std::optional<Address> MainWindow::pathfinderTarget() const {
  if (const CodeView *code = focusedCodeView())
    return code->text()->function();
  if (const ChooserView *chooser = focusedChooser())
    return chooser->currentAddress();
  return currentAddress();
}

PathfinderView *MainWindow::pathfinderForWaypoint() {
  // A new tab supports PreserveCurrentTab. Restoring a previously closed
  // one from its saved slot can instead select it, hiding the source.
  auto *source = dockForView(browserView());
  const QPointer<QWidget> focus = commandFocusWidget();
  openDock(dockNamed(QString::fromLatin1(PathfinderDock)),
           KDDockWidgets::Location_None,
           KDDockWidgets::InitialVisibilityOption::PreserveCurrentTab);
  if (source && !source->dockWidget()->isCurrentTab()) {
    source->setAsCurrentTab();
    if (focus)
      focus->setFocus();
  }
  return pathfinder_;
}

std::optional<Address> MainWindow::imageBase() const {
  return addressValue(
      session_.metadata().value(QStringLiteral("base_address")));
}

QString MainWindow::inputSha256() const {
  const QJsonObject &metadata = session_.metadata();
  if (const QString hash = metadata.value(QStringLiteral("sha256")).toString();
      !hash.isEmpty())
    return hash;
  // A worker before metadata named the hash names it with the project.
  return metadata.value(QStringLiteral("project"))
      .toObject()
      .value(QStringLiteral("input"))
      .toObject()
      .value(QStringLiteral("sha256"))
      .toString();
}

std::optional<DeepLink> MainWindow::linkHere() const {
  const auto base = imageBase();
  if (!session_.loaded() || !base)
    return std::nullopt;
  DeepLink link;
  link.input = session_.fileName();
  link.sha256 =
      inputSha256().left(::neverd::limits::gui_config::kCopiedLinkHashDigits);
  const auto at = [&](LinkResource resource, Address address,
                      std::optional<LinkView> view =
                          std::nullopt) -> std::optional<DeepLink> {
    link.resource = resource;
    link.rva = address - *base;
    link.view = view;
    return link;
  };
  if (const CodeView *code = focusedCodeView()) {
    const auto function = code->text()->function();
    if (!function)
      return std::nullopt;
    if (!CodeView::isSource(code->representation()))
      return at(LinkResource::Functions, *function);
    // A line of the pseudocode, where IDA's links name only the function.
    const auto line = code->text()->currentAddress();
    return line && *line != *function
               ? at(LinkResource::Addresses, *line, LinkView::Pseudocode)
               : at(LinkResource::Functions, *function, LinkView::Pseudocode);
  }
  if (ChooserView *chooser = focusedChooser()) {
    const auto address = chooser->currentAddress();
    if (!address)
      return std::nullopt;
    switch (chooser->model().kind()) {
    case ChooserKind::Functions:
      return at(LinkResource::Functions, *address);
    case ChooserKind::Names:
      return at(LinkResource::Names, *address);
    case ChooserKind::Imports:
      return at(LinkResource::Imports, *address);
    case ChooserKind::Exports:
      return at(LinkResource::Exports, *address);
    case ChooserKind::Segments:
      return at(LinkResource::Segments, *address);
    case ChooserKind::Strings:
      return at(LinkResource::Strings, *address);
    case ChooserKind::Bookmarks:
      return at(LinkResource::Bookmarks, *address);
    default:
      return at(LinkResource::Addresses, *address);
    }
  }
  for (QWidget *widget = commandFocusWidget(); widget;
       widget = widget->parentWidget()) {
    if (widget == localTypes_) {
      if (localTypes_->currentType().isEmpty())
        return std::nullopt;
      link.resource = LinkResource::Types;
      link.name = localTypes_->currentType();
      return link;
    }
    if (widget == hex_) {
      if (const auto address = hex_->currentAddress())
        return at(LinkResource::Addresses, *address, LinkView::Hexdump);
      return std::nullopt;
    }
  }
  const auto address = currentAddress();
  if (!address)
    return std::nullopt;
  if (disassembly_->graphMode())
    return at(LinkResource::Addresses, *address, LinkView::Graph);
  if (currentFunction() == address)
    return at(LinkResource::Functions, *address, LinkView::Disasm);
  return at(LinkResource::Addresses, *address);
}

void MainWindow::copyLink() {
  const auto link = linkHere();
  if (!link)
    return;
  const QString text = formatDeepLink(*link);
  QApplication::clipboard()->setText(text);
  // As IDA echoes the link it copies.
  output_->append(tr("Copied link: %1").arg(text), 0);
}

void MainWindow::reportLinkError(const QString &error) {
  if (!error.isEmpty())
    output_->append(error, 2);
}

QString MainWindow::startWorkbench(const QStringList &arguments) const {
  QStringList command{QStringLiteral("--worker"), session_.workerPath()};
  if (!layoutPath_.isEmpty())
    command << QStringLiteral("--fresh-layout");
  QProcess launcher;
  launcher.setProgram(workbenchProgram_.isEmpty()
                          ? QCoreApplication::applicationFilePath()
                          : workbenchProgram_);
  launcher.setArguments(command + arguments);
  return launcher.startDetached() ? QString() : launcher.errorString();
}

void MainWindow::jumpToLink() {
  // A link on the clipboard, as one pasted from a chat, is offered.
  const QString clipboard = QApplication::clipboard()->text().trimmed();
  const auto text =
      commandInput(commandWindow(),
                   {tr("Jump to link"), tr("Link:"), QStringLiteral("link"),
                    JumpDialog::tr("Jump"),
                    tr("%1 or %2")
                        .arg(leftToRight(QStringLiteral("neverd://")),
                             leftToRight(QStringLiteral("ida://")))},
                   looksLikeDeepLink(clipboard) ? clipboard : QString());
  if (text.trimmed().isEmpty())
    return;
  const ParsedLink parsed = parseDeepLink(text);
  if (!parsed.link) {
    output_->append(tr("Not a link to follow: %1").arg(parsed.error), 2);
    return;
  }
  openLink(*parsed.link);
}

void MainWindow::openPendingLink() {
  if (!pendingLink_ || !session_.loaded() || space_.empty())
    return;
  auto [link, done] = *std::exchange(pendingLink_, std::nullopt);
  // The link's place, not the project's last one.
  initialAddress_.reset();
  restoreGraph_ = false;
  openLink(link, std::move(done));
}

void MainWindow::openLink(const DeepLink &link,
                          std::function<void(const QString &)> done) {
  // A link that comes while the program opens waits for its addresses.
  if (session_.loaded() && space_.empty()) {
    if (pendingLink_ && pendingLink_->second)
      pendingLink_->second(tr("Another link took this one's place."));
    pendingLink_ = {link, std::move(done)};
    return;
  }
  const auto finish = [this, done = std::move(done)](const QString &error) {
    reportLinkError(error);
    if (done)
      done(error);
  };
  if (!session_.loaded())
    return finish(tr("No program is open to follow the link in."));
  const QString hash = inputSha256();
  if (!link.namesHash(hash))
    return finish(tr("The link names another build of the input: its "
                     "SHA-256 starts %1, and that of %2 starts %3.")
                      .arg(link.sha256, session_.fileName(),
                           hash.left(link.sha256.size())));
  // As IDA does, a link that names another file is followed here anyway.
  if (!link.input.isEmpty() && link.sha256.isEmpty() &&
      !linkNamesInput(link.input, session_.fileName()))
    output_->append(tr("The link names %1, not %2; following it here.")
                        .arg(link.input, session_.fileName()),
                    1);
  const quint64 epoch = session_.epoch();
  const auto serial = ++codeNavigationSerial_;
  if (link.resource == LinkResource::Types) {
    session_.read(
        QStringLiteral("local_type"), {{QStringLiteral("name"), link.name}},
        this,
        [this, link, finish, epoch, serial](const QJsonObject &) {
          if (session_.epoch() != epoch)
            return finish(tr("The program changed before the link opened."));
          if (serial != codeNavigationSerial_)
            return finish(tr("Another link took this one's place."));
          openDock(dockNamed(QString::fromLatin1(LocalTypesDock)));
          localTypes_->showType(link.name);
          finish({});
        },
        [link, finish](const QString &, const QString &) {
          finish(tr("No local type is named %1.").arg(link.name));
        });
    return;
  }
  const auto base = imageBase();
  const auto address = base ? link.address(*base) : std::nullopt;
  if (!address || !space_.regionOf(*address))
    return finish(
        tr("The link's address %1 is not in %2.")
            .arg(address ? displayAddress(*address) : QStringLiteral("?"),
                 session_.fileName()));
  const LinkView view = link.shownView();
  if (link.resource == LinkResource::Bookmarks &&
      std::none_of(bookmarks_.begin(), bookmarks_.end(),
                   [&](const QJsonValue &row) {
                     return addressValue(row.toObject().value(
                                QStringLiteral("address"))) == address;
                   }))
    return finish(tr("No bookmark is at %1.").arg(displayAddress(*address)));
  const auto kind = [&]() -> std::optional<ChooserKind> {
    switch (link.resource) {
    case LinkResource::Strings:
      return ChooserKind::Strings;
    case LinkResource::Segments:
      return ChooserKind::Segments;
    case LinkResource::Names:
      return ChooserKind::Names;
    case LinkResource::Imports:
      return ChooserKind::Imports;
    case LinkResource::Exports:
      return ChooserKind::Exports;
    default:
      return std::nullopt;
    }
  }();
  if (kind) {
    chooserDock(*kind);
    choosers_.value(int(*kind))
        ->locateAddress(*address, [this, address = *address, view, finish,
                                   epoch, serial](std::optional<int> row,
                                                  const QString &error) {
          if (session_.epoch() != epoch)
            return finish(tr("The program changed before the link opened."));
          if (serial != codeNavigationSerial_)
            return finish(tr("Another link took this one's place."));
          if (!row)
            return finish(error);
          showLinkedAddress(address, view);
          finish({});
        });
    return;
  }
  if (link.resource != LinkResource::Functions) {
    showLinkedAddress(*address, view);
    return finish({});
  }
  if (const auto function =
          disassembly_->listing()->loadedFunctionAt(*address)) {
    showLinkedAddress(*function, view);
    return finish({});
  }
  // A function, named by an address in it, shows from its entry.
  session_.read(
      QStringLiteral("resolve"),
      {{QStringLiteral("query"), hexAddress(*address)}}, this,
      [this, address = *address, view, finish, epoch,
       serial](const QJsonObject &payload) {
        if (session_.epoch() != epoch)
          return finish(tr("The program changed before the link opened."));
        if (serial != codeNavigationSerial_)
          return finish(tr("Another link took this one's place."));
        const auto function =
            addressValue(payload.value(QStringLiteral("function_address")));
        if (!function)
          return finish(
              tr("No function is at %1.").arg(displayAddress(address)));
        showLinkedAddress(*function, view);
        finish({});
      },
      [finish](const QString &, const QString &message) { finish(message); });
}

void MainWindow::showLinkedAddress(Address address, LinkView view) {
  // A list shows its row beside the disassembly, which goes there too.
  const auto list = [this, address](ChooserKind kind) {
    navigate(address);
    if (kind == ChooserKind::Functions) {
      openDock(docks_.value(FunctionsDock), KDDockWidgets::Location_OnLeft);
      functions_->revealAddress(address);
      return;
    }
    auto *dock = chooserDock(kind);
    openDock(dock);
    choosers_.value(int(kind))->revealAddress(address);
  };
  switch (view) {
  case LinkView::Disasm:
    // Leaving the graph may restore its old cursor in the listing. Do that
    // before the requested jump, and retire any deferred graph switch.
    disassembly_->setGraphMode(false);
    navigate(address);
    return;
  case LinkView::Graph: {
    navigate(address);
    const auto epoch = session_.epoch();
    const auto serial = codeNavigationSerial_;
    QTimer::singleShot(0, this, [this, epoch, serial] {
      if (session_.loaded() && session_.epoch() == epoch &&
          serial == codeNavigationSerial_ && !disassembly_->graphMode())
        toggleGraph();
    });
    return;
  }
  case LinkView::Pseudocode:
    navigate(address);
    showPseudocode(CodeView::pseudocodeRepresentation(), CodeOpen::Switch);
    return;
  case LinkView::Hexdump:
    navigate(address);
    if (auto *dock = docks_.value(HexDock)) {
      openDock(dock);
    }
    return;
  case LinkView::Functions:
    return list(ChooserKind::Functions);
  case LinkView::Segments:
    return list(ChooserKind::Segments);
  case LinkView::Names:
    return list(ChooserKind::Names);
  case LinkView::Imports:
    return list(ChooserKind::Imports);
  case LinkView::Exports:
    return list(ChooserKind::Exports);
  case LinkView::Strings:
    return list(ChooserKind::Strings);
  case LinkView::Bookmarks:
    return list(ChooserKind::Bookmarks);
  case LinkView::Types:
    return;
  }
}

QJsonObject MainWindow::instanceInfo() const {
  QJsonObject info{
      {QStringLiteral("version"), QCoreApplication::applicationVersion()},
      {QStringLiteral("loaded"), session_.loaded()}};
  if (!session_.loaded()) {
    if (session_.opening()) {
      info.insert(QStringLiteral("opening"), session_.openingFile());
    } else if (hasBytecode()) {
      // Keep "loaded" reserved for native projects. Never publish a path,
      // draft or cursor as part of document discovery.
      auto document = bytecode_->identity();
      if (!document.isEmpty()) {
        document["generation"] =
            session_.pluginServices().currentContext()["project_id"];
        document["revision"] = QStringLiteral("1");
        document["project"] = QFileInfo(bytecode_->path()).fileName();
        info["reader"] = document;
      }
    }
    return info;
  }
  info.insert("generation",
              instanceGeneration_ + "/" + QString::number(session_.epoch()));
  info.insert("revision", session_.revision());
  info.insert(QStringLiteral("input"), session_.filePath());
  info.insert(QStringLiteral("input_name"), session_.fileName());
  info.insert(QStringLiteral("project"), session_.projectPath());
  info.insert(QStringLiteral("sha256"), inputSha256());
  info.insert(QStringLiteral("analysis_complete"), session_.analysisComplete());
  if (const auto address = currentAddress()) {
    QJsonObject location{{QStringLiteral("address"), hexAddress(*address)}};
    if (const auto base = imageBase())
      location.insert(QStringLiteral("rva"), hexAddress(*address - *base));
    if (const auto function = currentFunction())
      location.insert(QStringLiteral("function"), hexAddress(*function));
    info.insert(QStringLiteral("location"), location);
  }
  return info;
}

void MainWindow::activateFunction(Address address) {
  ++codeNavigationSerial_;
  if (!session_.loaded())
    return;
  auto *view = lastCodeView_.data();
  if (!view || !view->isVisible()) {
    navigate(address);
    return;
  }
  const auto position = view->text()->currentAddress();
  navigateCodeFunction(view, address, address,
                       position ? position : view->text()->function());
}

void MainWindow::navigateCodeFunction(CodeView *view, Address address,
                                      Address function,
                                      std::optional<Address> from) {
  // The shared history and background listing follow without changing the
  // originating code window or its representation, including a pinned view.
  // Back returns the code to the place it leaves, at the stop it leaves.
  if (const auto origin = from ? from : disassembly_->currentAddress())
    view->text()->keepPlace(*origin);
  // Fetch the visible document before the listing. Both FAST and listing
  // reads use the owner worker, and a cold listing page may need recovery.
  if (view->text()->function() != function)
    view->showFunction(function);
  disassembly_->navigate(address, true, from);
  for (auto *dock : std::as_const(docks_))
    if (dock && dock->widget() == view) {
      dock->raise();
      break;
    }
  view->window()->activateWindow();
  view->text()->setFocus();
  updateActions();
}

void MainWindow::navigate(Address address) {
  ++codeNavigationSerial_;
  hexFollower_.clear();
  if (!session_.loaded())
    return;
  auto *view = disassembly_;
  for (auto *dock : std::as_const(docks_))
    if (dock->widget() == view) {
      openDock(dock);
      break;
    }
  disassembly_ = view;
  view->navigate(address, true);
  view->focusContent();
}

void MainWindow::jump(Address address) {
  ++codeNavigationSerial_;
  if (!session_.loaded())
    return;
  if (!hexActive_ || !hex_->isVisible()) {
    navigate(address);
    return;
  }
  disassembly_->navigate(address, true);
  hex_->setCurrent(address);
  hex_->setFocus();
}

void MainWindow::activateCodeName(CodeView *view, const QString &name,
                                  bool selectSourceAddress) {
  if (hasBytecode())
    return;
  const auto serial = ++codeNavigationSerial_;
  const auto epoch = session_.epoch();
  const auto source = view->text()->function();
  const auto position = view->text()->currentAddress();
  const auto from = position ? position : source;
  const auto representation = view->representation();
  const auto sourceOptions = view->text()->sourceOptions();
  session_.read(
      QStringLiteral("resolve"), {{"query", name}}, view,
      [this, view, serial, epoch, source, from, representation, sourceOptions,
       name, selectSourceAddress](const QJsonObject &payload) {
        if (serial != codeNavigationSerial_ || epoch != session_.epoch() ||
            view->text()->function() != source ||
            view->text()->sourceOptions() != sourceOptions ||
            view->representation() != representation || !view->isVisible())
          return;
        const auto address = addressValue(payload.value("address"));
        const auto function = addressValue(payload.value("function_address"));
        if (function && !payload.value("import").toBool()) {
          navigateCodeFunction(view, address.value_or(*function), *function,
                               from);
          if (selectSourceAddress)
            view->text()->selectAddress(address.value_or(*function));
        } else if (address) {
          // Data and import slots retain ordinary address navigation.
          jump(*address);
        } else {
          navigateExpression(name);
        }
      },
      [this, view, name, serial, epoch, source, representation,
       sourceOptions](const QString &code, const QString &error) {
        if (serial != codeNavigationSerial_ || epoch != session_.epoch() ||
            view->text()->function() != source ||
            view->text()->sourceOptions() != sourceOptions ||
            view->representation() != representation || !view->isVisible())
          return;
        // What the code declares but the binary does not name, such as an
        // LLVM intrinsic, shows at its declaration.
        if (!view->text()->showUnresolvedDeclaration(name) &&
            !isMissingPseudocodeSymbol(representation, code))
          output_->append(tr("Cannot jump to %1: %2")
                              .arg(name, workerDiagnostic("resolve", error)),
                          2);
      });
}

void MainWindow::navigateExpression(const QString &text) {
  ++codeNavigationSerial_;
  resolveExpression(
      session_, this, text, currentAddress(),
      [this, text](std::optional<Address> value, const QString &error) {
        if (value)
          jump(*value);
        else
          output_->append(tr("Cannot jump to %1: %2").arg(text, error), 2);
      });
}

void MainWindow::navigateHistory(bool forward, std::size_t steps) {
  if (hasBytecode()) {
    bytecode_->navigateHistory(forward, steps);
    return;
  }
  const auto serial = ++codeNavigationSerial_;
  hexFollower_.clear();
  if (forward ? !disassembly_->canGoForward() : !disassembly_->canGoBack())
    return;
  if (auto *view = focusedCodeView()) {
    // Coming back to this stop returns the code to where it is now.
    if (const auto address = disassembly_->currentAddress())
      view->text()->keepPlace(*address);
    const auto epoch = session_.epoch();
    connect(
        disassembly_->listing(), &ListingView::jumpSettled, view,
        [this, view, serial, epoch] {
          if (serial != codeNavigationSerial_ || epoch != session_.epoch() ||
              !view->isVisible())
            return;
          // The listing has landed; a graph may still be laying it out.
          const auto function = disassembly_->listing()->currentFunction();
          const auto address = disassembly_->listing()->currentAddress();
          if (function && view->text()->function() != function) {
            view->showFunction(*function);
            // The code goes back to the cursor and view it left there, as
            // Hex-Rays' Esc does; a stop it never made opens the function.
            if (address)
              view->text()->returnToPlace(*address);
          }
          // Within the function the code goes back to the row it left, such
          // as the goto whose label it went to, and to its place there.
          else if (address) {
            view->text()->revealAddress(*address);
            view->text()->returnToPlace(*address);
          }
          view->text()->setFocus();
        },
        Qt::SingleShotConnection);
  }
  QScopedValueRollback<bool> guard(codeHistoryNavigation_, true);
  if (forward)
    disassembly_->goForward(steps);
  else
    disassembly_->goBack(steps);
}

void MainWindow::addHistoryLists(QToolBar &toolbar) {
  for (const bool forward : {false, true}) {
    auto *button = qobject_cast<QToolButton *>(toolbar.widgetForAction(
        actions_.action(forward ? ActionId::JumpForward : ActionId::JumpBack)));
    if (!button)
      continue;
    // The button's own list: the Jump menu keeps its commands.
    auto *menu = new QMenu(button);
    connect(menu, &QMenu::aboutToShow, this,
            [this, menu, forward] { showHistoryList(*menu, forward); });
    button->setMenu(menu);
    button->setPopupMode(QToolButton::MenuButtonPopup);
  }
}

void MainWindow::showHistoryList(QMenu &menu, bool forward) {
  menu.clear();
  if (hasBytecode()) {
    const auto version = bytecode_->code()->text()->documentVersion();
    std::size_t steps = 0;
    for (auto title : bytecode_->stops(forward)) {
      // Keep a long member's line or PC visible. A tab in its name
      // isn't a menu shortcut.
      title.replace(u'\t', u' ');
      auto label = menu.fontMetrics().elidedText(
          title, Qt::ElideMiddle,
          ::neverd::limits::gui_config::kMenuLabelWidth);
      auto *item = menu.addAction(label.replace(u'&', QStringLiteral("&&")));
      item->setToolTip(Qt::convertFromPlainText(title));
      item->setStatusTip(title);
      connect(item, &QAction::triggered, this,
              [this, forward, steps = ++steps, version] {
                if (hasBytecode() && !session_.opening() &&
                    bytecode_->code()->text()->documentVersion() == version)
                  bytecode_->navigateHistory(forward, steps);
              });
    }
    return;
  }
  const auto stops = disassembly_->stops(forward);
  const int digits = session_.bitness() == 64 ? 16 : 8;
  // The code in focus goes back along: a stop it left names the line it
  // returns to, as Hex-Rays' history names it.
  const QPointer<CodeView> code = focusedCodeView();
  for (std::size_t i = 0;
       i < std::min(stops.size(),
                    ::neverd::limits::gui::kMainWindowHistoryListStops);
       ++i) {
    const Address address = stops[i];
    auto *action = menu.addAction(displayAddress(address, digits));
    connect(action, &QAction::triggered, this, [this, forward, steps = i + 1] {
      navigateHistory(forward, steps);
    });
    // As in IDA's list, the stop's place, then the instruction or data there.
    session_.read(
        QStringLiteral("listing"),
        {{"address", hexAddress(address)},
         {"before", 0},
         {"after", 0},
         {"complete_anchor_item", true}},
        action,
        [this, action, address, digits, code](const QJsonObject &payload) {
          for (const auto &value : payload.value("lines").toArray()) {
            const auto line = value.toObject();
            const auto kind = line.value("kind").toString();
            if (kind != QLatin1String("insn") && kind != QLatin1String("data"))
              continue;
            QString place;
            if (const auto function =
                    addressValue(line.value("function_address"))) {
              place = line.value("function").toString();
              if (const auto kept =
                      code ? code->text()->keptLine(address, *function)
                           : std::nullopt)
                place += QLatin1Char(':') + QString::number(*kept);
              else if (address != *function)
                place += QLatin1Char('+') + displayAddress(address - *function);
              place += QStringLiteral(" (%1)").arg(displayAddress(address));
            } else if (const auto *region = space_.regionOf(address)) {
              place = region->name + QLatin1Char(':') +
                      displayAddress(address, digits);
            } else {
              place = displayAddress(address, digits);
            }
            action->setText(
                (place + QLatin1Char('\t') +
                 line.value("text").toString().simplified())
                    .replace(QLatin1Char('&'), QStringLiteral("&&")));
            return;
          }
        },
        [](const QString &, const QString &) {});
  }
}

void MainWindow::synchronize(Address address, QObject *source) {
  navigationBand_->setCurrent(address);
  // A refresh may resolve an operand byte back to its instruction start.
  // Keep the active Hex cursor on the edited byte.
  if (!hexActive_ && source != hex_ && source != hexFollower_)
    hex_->setCurrent(address, 1);
  const auto function = currentFunction();
  session_.publishSelection(address, function, QStringLiteral("disassembly"));
  // The user's own move in the disassembly takes the code windows showing
  // its function to the instruction's rows. One showing another function
  // stays: following it would decompile on every step.
  if (synchronizeCode_ && function &&
      disassembly_->isAncestorOf(QApplication::focusWidget()))
    for (auto *view : visibleCodeViews())
      if (view->text()->function() == function)
        view->text()->revealAddress(address);
  updateActions();
}

QVector<CodeView *> MainWindow::visibleCodeViews() const {
  QVector<CodeView *> views;
  for (auto *dock : codeDocks_)
    if (auto *view = static_cast<CodeView *>(dock->widget()); view->isVisible())
      views.append(view);
  return views;
}

//===----------------------------------------------------------------------===//
// Actions
//===----------------------------------------------------------------------===//

void MainWindow::connectActions() {
  connectPatchActions();
  const auto on = [this](ActionId id, auto slot) {
    connect(actions_.action(id), &QAction::triggered, this, slot);
  };
  on(ActionId::FileNewInstance, [this] {
    if (const QString error = startWorkbench(); !error.isEmpty())
      output_->append(tr("Cannot start a new instance: %1").arg(error), 2);
  });
  on(ActionId::FileOpen, [this] { openDialog(); });
  connectReviewActions();
  on(ActionId::FileJVMRecovery, [this] {
    if (!jvmRecovery_)
      jvmRecovery_ = new JVMRecoveryDialog(session_.workerPath(), this);
    jvmRecovery_->show();
    jvmRecovery_->raise();
    jvmRecovery_->activateWindow();
  });
  on(ActionId::FilePythonRecovery, [this] {
    if (!pythonRecovery_) {
      pythonRecovery_ = new ScriptRecoveryDialog(session_.workerPath(), this,
                                                 ScriptLanguage::Python);
      connect(pythonRecovery_, &ScriptRecoveryDialog::nativeReady, this,
              &MainWindow::openFile);
    }
    pythonRecovery_->show();
    pythonRecovery_->raise();
    pythonRecovery_->activateWindow();
  });
  on(ActionId::FileLuaRecovery, [this] {
    if (!luaRecovery_)
      luaRecovery_ = new ScriptRecoveryDialog(session_.workerPath(), this);
    luaRecovery_->show();
    luaRecovery_->raise();
    luaRecovery_->activateWindow();
  });
  on(ActionId::FileReload, [this] {
    if (hasBytecode())
      openFile(bytecode_->path());
    else
      reloadInput();
  });
  on(ActionId::FileLoadPdb, [this] { loadPdb(); });
  on(ActionId::FileLoadDwarf, [this] { loadDwarf(); });
  on(ActionId::FileLoadMap, [this] { loadMap(); });
  on(ActionId::FileLoadHeader, [this] { loadHeader(); });
  on(ActionId::FileLoadSignatures, [this] {
    const auto path = QFileDialog::getOpenFileName(
        commandWindow(), tr("Load signature pack"), {},
        tr("Signature packs (*.pat *.npat *.json);;All files (*)"));
    if (!path.isEmpty())
      session_.loadSignatures(path, false);
  });
  on(ActionId::FileLoadSignatureTree, [this] {
    const auto path = QFileDialog::getExistingDirectory(
        commandWindow(), tr("Signature directory"));
    if (!path.isEmpty())
      session_.loadSignatures(path, true);
  });
  on(ActionId::FileLoadBundledSignatures, [this] {
    const auto tree = Session::bundledSignatureTree();
    // The summary, or why nothing was applied, is written to Output.
    if (auto *output = docks_.value(OutputDock)) {
      if (!output->isOpen())
        openDock(output, KDDockWidgets::Location_OnBottom);
      output->setAsCurrentTab();
    }
    if (!QFileInfo(tree).isDir()) {
      output_->append(
          tr("No bundled signature folder at %1")
              .arg(QDir::toNativeSeparators(tree)),
          1);
      signatureLibrary_->offerDownload(tree);
    } else
      session_.loadBundledSignatures();
  });
  on(ActionId::FileExportListing, [this] { exportCurrent(false); });
  on(ActionId::FileExportPseudocode, [this] { exportCurrent(true); });
  on(ActionId::FileSave, [this] { session_.save(); });
  on(ActionId::FilePackDatabase, [this] { packDatabase(); });
  on(ActionId::FileClose, [this] {
    if (objectInspector_ &&
        !objectInspector_->requestTargetChange(
            this, [this] { actions_.action(ActionId::FileClose)->trigger(); }))
      return;
    if (!hasBytecode()) {
      session_.closeFile();
      return;
    }
    closeBytecode();
    updateObjectInspector();
    updateTitle();
    updateStatusBar();
    updateActions();
    primaryDisassembly_->focusContent();
  });
  on(ActionId::FileQuickStart, [this] { showQuickStart(); });
  on(ActionId::FileExit, [this] { close(); });

  on(ActionId::EditUndo, [this] { session_.undo(); });
  on(ActionId::EditRedo, [this] { session_.redo(); });
  on(ActionId::EditCopy, [this] { copySelection(); });
  on(ActionId::EditExportData, [this] { exportData(); });
  on(ActionId::EditCopyAddress, [this] {
    if (const auto address = currentAddress())
      QApplication::clipboard()->setText(hexAddress(*address));
  });
  on(ActionId::EditRename, [this] { rename(); });
  on(ActionId::EditAddAnalysisSection, [this] { addAnalysisSection(); });
  on(ActionId::EditRepeatableComment, [this] { comment(); });
  on(ActionId::EditBookmark, [this] {
    const auto address = currentAddress();
    if (!address)
      return;
    const auto key = hexAddress(*address);
    const auto current = std::find_if(
        bookmarks_.cbegin(), bookmarks_.cend(),
        [&key](const QJsonValue &value) {
          return value.toObject().value("address").toString() == key;
        });
    const bool rename = current != bookmarks_.cend();
    const auto initial = rename ? (*current).toObject().value("text").toString()
                                : displayAddress(*address);
    const auto epoch = session_.epoch();
    const auto text =
        bookmarkDescription(commandWindow(), *address, rename, initial);
    if (!text || session_.epoch() != epoch)
      return;
    // Use the latest rows: a shared project's bookmarks may have changed
    // while the dialog was open. Keep any note on the existing bookmark.
    auto rows = bookmarks();
    bool renamed = false;
    for (auto &&value : rows)
      if (auto row = value.toObject(); row.value("address").toString() == key) {
        row.insert(QStringLiteral("text"), *text);
        value = row;
        renamed = true;
      }
    if (!renamed)
      rows.append(QJsonObject{{"address", key}, {"text", *text}});
    setBookmarks(rows);
  });

  on(ActionId::JumpOperand, [this] {
    if (const auto target = disassembly_->operandTarget())
      navigate(*target);
  });
  on(ActionId::JumpNewWindow, [this] {
    if (const auto target = disassembly_->operandTarget())
      jumpNewWindow(*target);
  });
  on(ActionId::EditCreateFunction, [this] {
    if (const auto address = currentAddress())
      session_.createFunction(*address);
  });
  on(ActionId::EditFunction, [this] {
    if (const auto function = commandFunction())
      editFunction(*function);
  });
  on(ActionId::EditDeleteFunction, [this] {
    if (const auto function = commandFunction())
      session_.deleteFunction(*function);
  });
  // An operand's number shows in the base the user picks, with its sign or
  // bits changed: the number under the cursor, else the line's last number.
  // A pseudocode number takes the bases, H toggling between hexadecimal and
  // decimal as Hex-Rays' H does.
  const auto formatOperand = [this](const QString &action) {
    if (auto *code = focusedCodeView()) {
      if (action == QLatin1String("decimal"))
        formatCodeNumber(code, std::nullopt);
      else if (const auto radix = literalRadixNamed(action.toStdString()))
        formatCodeNumber(code, *radix);
      return;
    }
    if (const auto address = currentAddress())
      session_.formatOperand(*address, disassembly_->currentOperand(), action);
  };
  for (const auto &[id, action] : {
#define NEVERD_OPERAND_BASE(Id, Spelling)                                      \
  std::pair{ActionId::EditOperand##Id, QStringLiteral(Spelling)},
#include "neverd/OperandFormats.def"
           std::pair{ActionId::EditOperandNegate, QStringLiteral("negate")},
           std::pair{ActionId::EditOperandInvert, QStringLiteral("invert")}})
    // A structure offset names a type the user picks first.
    on(id, [this, formatOperand, action] {
      if (action == QLatin1String("enum"))
        editDataPresentation("enum");
      else if (action == QLatin1String("struct"))
        chooseStructOffset();
      else
        formatOperand(action);
    });
  // Data items are the disassembly's; a pseudocode window keeps its keys.
  for (const auto &[id, action] :
       {std::pair{ActionId::EditDefineCode, QStringLiteral("code")},
        std::pair{ActionId::EditDefineData, QStringLiteral("data")},
        std::pair{ActionId::EditDefineString, QStringLiteral("string")},
        std::pair{ActionId::EditUndefine, QStringLiteral("undefine")}})
    on(id, [this, action] {
      if (focusedCodeView())
        return;
      if (const auto address = currentAddress())
        session_.defineItem(*address, action);
    });
  on(ActionId::EditSetType, [this] { setType(); });
  on(ActionId::EditSplitVariable, [this] { editVariable("split"); });
  on(ActionId::EditMapVariable, [this] { editVariable("map"); });
  on(ActionId::EditUnmapVariable, [this] { editVariable("unmap"); });
  on(ActionId::EditUnsplitVariable, [this] { editVariable("unsplit"); });
  on(ActionId::EditResetVariables, [this] { editVariable("clear"); });
  on(ActionId::EditMakeArray, [this] { editDataPresentation("array"); });
  on(ActionId::EditMakeAlignment,
     [this] { editDataPresentation("alignment"); });
  on(ActionId::EditStackFrame, [this] { editStackFrame(0); });
  on(ActionId::EditStackPointer, [this] { editStackFrame(1); });
  on(ActionId::EditStackOperand, [this] { editStackFrame(2); });
  on(ActionId::EditCallType, [this] { editCallType(); });
  on(ActionId::EditResetCallTypes, [this] { editCallType(true); });
  on(ActionId::EditConvertToStruct, [this] { convertToStruct(); });
  for (const bool forward : {false, true})
    on(forward ? ActionId::JumpForward : ActionId::JumpBack, [this, forward] {
      if (auto *view = focusedCodeView();
          view && view->text()->navigateHelper(forward)) {
        ++codeNavigationSerial_;
        return;
      }
      navigateHistory(forward);
    });
  on(ActionId::JumpNextFunction, [this] { stepFunction(true); });
  on(ActionId::JumpPreviousFunction, [this] { stepFunction(false); });
  on(ActionId::JumpPseudocode, [this] {
    if (hasBytecode()) {
      actions_
          .action(focusedCodeView() ? ActionId::ViewDisassembly
                                    : ActionId::ViewPseudocode)
          ->trigger();
      return;
    }
    // From any pseudocode or IR window back to the disassembly.
    if (auto *view = focusedCodeView()) {
      tabCodeView_ = view;
      if (const auto address = view->text()->currentAddress())
        navigate(*address);
      else if (const auto function = view->text()->function()) {
        output_->append(tr("This source line has no instruction address "
                           "mapping; showing the function entry"),
                        1);
        navigate(*function);
      }
    } else {
      showPseudocode(tabCodeView_ ? tabCodeView_->representation()
                                  : CodeView::pseudocodeRepresentation(),
                     CodeOpen::Switch);
    }
  });
  on(ActionId::JumpAnywhere, [this] { jumpAnywhere(); });
  on(ActionId::JumpByName,
     [this] { chooseLocation(ChooserKind::Names, ActionId::JumpByName); });
  on(ActionId::JumpFunction, [this] {
    if (hasBytecode()) {
      openDock(docks_.value(FunctionsDock), KDDockWidgets::Location_OnLeft);
      bytecode_->focusFilter();
      return;
    }
    chooseLocation(ChooserKind::Functions, ActionId::JumpFunction);
  });
  on(ActionId::JumpSegment,
     [this] { chooseLocation(ChooserKind::Segments, ActionId::JumpSegment); });
  on(ActionId::JumpEntry,
     [this] { chooseLocation(ChooserKind::Exports, ActionId::JumpEntry); });
  // In a list window the current row is the item, as in the classic lists:
  // cross references to a string are those of the selected string.
  on(ActionId::JumpXrefsTo, [this] {
    auto *list = focusedChooser();
    showCrossReferences(list ? list->referenceTarget() : currentAddress(),
                        true);
  });
  on(ActionId::JumpXrefsFrom, [this] {
    auto *list = focusedChooser();
    showCrossReferences(list ? list->referenceTarget() : currentAddress(),
                        false);
  });
  on(ActionId::JumpXrefOperand, [this] {
    const auto target = disassembly_->operandTarget();
    showCrossReferences(target ? target : currentAddress(), true);
  });
  on(ActionId::JumpMark, [this] {
    auto *dock = chooserDock(ChooserKind::Bookmarks);
    choosers_.value(int(ChooserKind::Bookmarks))
        ->model()
        .setLocalRows(bookmarks());
    openSubview(dock);
  });

  on(ActionId::SearchText,
     [this] { searchBinary(QStringLiteral("text"), false); });
  on(ActionId::SearchNextText,
     [this] { searchBinary(QStringLiteral("text"), true); });
  on(ActionId::SearchBytes,
     [this] { searchBinary(QStringLiteral("bytes"), false); });
  on(ActionId::SearchNextBytes,
     [this] { searchBinary(QStringLiteral("bytes"), true); });
  on(ActionId::SearchImmediate, [this] { searchBinary("immediate", false); });
  on(ActionId::SearchNextImmediate,
     [this] { searchBinary("immediate", true); });
  on(ActionId::FindRegisterDefinition,
     [this] { queryRegister("definitions"); });
  on(ActionId::FindRegisterUse, [this] { queryRegister("uses"); });
  on(ActionId::FindRegisterValue, [this] { queryRegister("value"); });
  on(ActionId::SearchHighlightUp, [this] { searchHighlight(false); });
  on(ActionId::SearchHighlightDown, [this] { searchHighlight(true); });
  on(ActionId::SearchLockHighlight, [this] { lockHighlight(std::nullopt); });
  for (int slot = 0; slot < HighlightLocks::Colors; ++slot)
    on(lockColorAction(slot), [this, slot] { lockHighlight(slot); });
  // Each color's entry shows its color.
  const auto paintLockSwatches = [this] {
    const auto &theme = Theme::instance();
    for (int slot = 0; slot < HighlightLocks::Colors; ++slot) {
      QPixmap swatch(32, 32);
      swatch.fill(Qt::transparent);
      QPainter painter(&swatch);
      painter.setRenderHint(QPainter::Antialiasing);
      painter.setPen(QPen(theme.color(ColorRole::ListingPlain), 1.5));
      painter.setBrush(theme.color(highlightLockRole(slot)));
      painter.drawRoundedRect(QRectF(5, 5, 22, 22), 5, 5);
      painter.end();
      actions_.action(lockColorAction(slot))->setIcon(QIcon(swatch));
    }
  };
  paintLockSwatches();
  connect(&Theme::instance(), &Theme::changed, this, paintLockSwatches);
  on(ActionId::SearchInView, [this] {
    if (hasBytecode() && bytecode_->isAncestorOf(commandFocusWidget())) {
      bytecode_->focusFilter();
      return;
    }
    auto *code = focusedCodeView();
    auto *source = browserView();
    if (!FindDialog)
      FindDialog = new FindInViewDialog(source);
    using Content = FindInViewDialog::Content;
    const auto kind = !hasBytecode()             ? Content::Native
                      : bytecode_->webDocument() ? Content::Web
                                                 : Content::Bytecode;
    FindDialog->search(code ? code->text() : nullptr, disassembly_->listing(),
                       kind);
    showModelessDialog(FindDialog, source, &session_);
  });

  on(ActionId::ViewQuickView, [this] { showCommandPalette(); });
  on(ActionId::ViewDisassembly, [this] {
    disassembly_ = primaryDisassembly_;
    overview_->setGraph(disassembly_->graph());
    openDock(docks_.value(DisassemblyDock));
    if (hasBytecode()) {
      disassembly_->window()->activateWindow();
      disassembly_->focusContent();
    }
  });
  on(ActionId::ViewToggleGraph, [this] { toggleGraph(); });
  actions_.action(ActionId::ViewFocusMode)->setCheckable(true);
  actions_.action(ActionId::ViewFocusMode)->setAutoRepeat(false);
  on(ActionId::ViewFocusMode, [this] { toggleFocusMode(); });
  on(ActionId::ViewPseudocode, [this] {
    if (hasBytecode()) {
      openCodeDock(docks_.value(PseudocodeDock));
      bytecode_->code()->window()->activateWindow();
      bytecode_->code()->text()->setFocus();
      return;
    }
    showPseudocode(CodeView::pseudocodeRepresentation(), CodeOpen::Generate);
  });
  for (const auto &[action, representation] :
       {std::pair{ActionId::ViewLLVMC, "llvmc"},
        {ActionId::ViewLowIR, "low"},
        {ActionId::ViewMedIR, "med"},
        {ActionId::ViewHighIR, "high"},
        {ActionId::ViewLLVMIR, "llvm"}})
    on(action, [this, representation] {
      showPseudocode(QString::fromLatin1(representation), CodeOpen::Generate);
    });
  on(ActionId::ViewHex, [this] {
    openDock(docks_.value(HexDock));
    hexActive_ = true;
    hex_->setFocus();
  });
  const auto openChooser = [this](ChooserKind kind) {
    openSubview(chooserDock(kind));
  };
  on(ActionId::ViewExports,
     [openChooser] { openChooser(ChooserKind::Exports); });
  on(ActionId::ViewImports,
     [openChooser] { openChooser(ChooserKind::Imports); });
  on(ActionId::ViewNames, [openChooser] { openChooser(ChooserKind::Names); });
  on(ActionId::ViewStrings,
     [openChooser] { openChooser(ChooserKind::Strings); });
  on(ActionId::ViewComputedStrings,
     [openChooser] { openChooser(ChooserKind::ComputedStrings); });
  // The list opens ready for a query, like a debugger's reference search.
  on(ActionId::SearchStringReferences, [this, openChooser] {
    openChooser(ChooserKind::StringReferences);
    choosers_.value(int(ChooserKind::StringReferences))->focusFilter();
  });
  on(ActionId::ViewSegments,
     [openChooser] { openChooser(ChooserKind::Segments); });
  on(ActionId::ViewFunctions, [this] {
    if (focusSidebar_) {
      focusSidebar_->reveal();
      focusFunctions_->table()->setFocus(Qt::ShortcutFocusReason);
      return;
    }
    openDock(docks_.value(FunctionsDock), KDDockWidgets::Location_OnLeft);
  });
  on(ActionId::ViewCrossReferences,
     [this] { showCrossReferences(currentAddress(), true); });
  on(ActionId::EditCopyLink, [this] { copyLink(); });
  on(ActionId::JumpLink, [this] { jumpToLink(); });
  on(ActionId::ViewPathfinder, [this] {
    openSubview(dockNamed(QString::fromLatin1(PathfinderDock)));
    pathfinder_->waypointList()->setFocus();
  });
  // The view the command came from keeps the focus, so that more of its
  // functions can join the path.
  on(ActionId::PathfinderNewPath, [this] {
    if (const auto target = pathfinderTarget())
      pathfinderForWaypoint()->startPath(*target);
  });
  on(ActionId::PathfinderAddWaypoint, [this] {
    if (const auto target = pathfinderTarget())
      pathfinderForWaypoint()->addWaypoint(*target);
  });
  on(ActionId::ViewBookmarks,
     [this] { actions_.action(ActionId::JumpMark)->trigger(); });
  on(ActionId::ViewOutput, [this] {
    openDock(docks_.value(OutputDock), KDDockWidgets::Location_OnBottom);
    output_->focusCommandLine();
  });
  on(ActionId::ViewGraphOverview, [this] {
    auto *dock = docks_.value(OverviewDock);
    if (dock->isOpen())
      dock->forceClose();
    else
      showOverview();
  });
  on(ActionId::ViewConnections, [this] { showConnections(); });
  on(ActionId::ViewExtensions,
     [this] { openSubview(dockNamed(QString::fromLatin1(ExtensionsDock))); });
  // A tab beside the disassembly, as IDA opens its subviews.
  on(ActionId::ViewLocalTypes, [this] {
    openSubview(dockNamed(QString::fromLatin1(LocalTypesDock)));
    localTypes_->focusFilter();
  });
  on(ActionId::ViewTypeLibraries, [this] {
    openSubview(dockNamed(QString::fromLatin1(TypeLibrariesDock)));
    typeLibraries_->table()->setFocus();
  });
  on(ActionId::ViewUndoHistory, [this] {
    const auto &history = session_.history();
    output_->append(tr("History: %1 entries, cursor %2")
                        .arg(history.value("total").toInt())
                        .arg(history.value("cursor").toInt()),
                    0);
  });
  on(ActionId::ViewCalculator, [this] { showCalculator(); });
  on(ActionId::ViewFullScreen, [this] {
    if (frame_)
      frame_->toggleFullScreen();
  });
  on(ActionId::ViewZoomIn, [] { Theme::instance().zoomCodeFont(1); });
  on(ActionId::ViewZoomOut, [] { Theme::instance().zoomCodeFont(-1); });
  on(ActionId::ViewZoomReset, [] { Theme::instance().resetCodeFontSize(); });

  on(ActionId::OptionsGeneral, [this] { showOptions(); });
  on(ActionId::OptionsStrings, [this] { showStringOptions(); });
  on(ActionId::OptionsColors, [this] { chooseTheme(); });
  on(ActionId::OptionsFont, [this] { chooseFont(); });
  on(ActionId::OptionsShortcuts, [this] { showShortcuts(); });
  on(ActionId::OptionsPalette, [this] { showCommandPalette(); });
  on(ActionId::OptionsRepeatPalette, [this] {
    for (auto *action : actions_.allActions())
      if (action->objectName() == lastPaletteCommand_ && action->isEnabled()) {
        action->trigger();
        return;
      }
  });
  on(ActionId::OptionsPlugins, [this] {
    auto *dialog =
        new PluginManagerDialog(session_.pluginServices(), commandView());
    showModelessDialog(dialog, dialog->parentWidget());
  });
  on(ActionId::OptionsModelScan, [this] {
    auto *dialog = new ModelScanDialog(session_.workerPath(), commandView());
    connect(dialog, &ModelScanDialog::nativeComponentRequested, this,
            &MainWindow::openFile);
    showModelessDialog(dialog, dialog->parentWidget());
  });
  on(ActionId::OptionsMemorySafetyScan, [this] {
    auto *dialog = new SafetyScanDialog(session_.queries(), commandView());
    showModelessDialog(dialog, dialog->parentWidget(), &session_);
  });
  on(ActionId::OptionsAnalyze, [this] { session_.analyzeWholeProgram(); });
  on(ActionId::OptionsCancel, [this] { session_.cancelReads(); });
  on(ActionId::OptionsRestartWorker, [this] { session_.restart(); });

  for (auto id : {ActionId::WindowsLayoutReading, ActionId::WindowsLayoutTypes,
                  ActionId::WindowsLayoutCompare})
    on(id, [this, id] { applyWorkspacePreset(id); });
  on(ActionId::WindowsLayoutPrevious,
     [this] { restoreWorkspace(previousWorkspace_); });
  on(ActionId::WindowsLayoutSave, [this] { saveWorkspaceAs(); });
  on(ActionId::WindowsSaveDesktop, [this] { saveDesktop(); });
  on(ActionId::WindowsLoadDesktop, [this] { restoreDesktop(); });
  on(ActionId::WindowsResetDesktop, [this] { resetDesktop(); });
  on(ActionId::WindowsNext, [this] { cycleWindows(true); });
  on(ActionId::WindowsPrevious, [this] { cycleWindows(false); });
  on(ActionId::WindowsClose, [this] {
    for (auto *dock : std::as_const(docks_))
      if (dock->isAncestorOf(QApplication::focusWidget()) &&
          dock != docks_.value(DisassemblyDock)) {
        if (dock->widget() == disassembly_) {
          disassembly_ = primaryDisassembly_;
          overview_->setGraph(disassembly_->graph());
        }
        dock->forceClose();
        return;
      }
  });
  on(ActionId::WindowsFocusCommand, [this] {
    openDock(docks_.value(OutputDock), KDDockWidgets::Location_OnBottom);
    output_->focusCommandLine();
  });
  on(ActionId::HelpContents, [] {
    QDesktopServices::openUrl(QUrl(QString::fromLatin1(DocumentationUrl)));
  });
  on(ActionId::HelpCheckUpdates, [this] { showCheckUpdates(true); });
  on(ActionId::HelpAbout, [this] { showAbout(); });
  // One inspector holds what is known of an instruction. Inspect opens it on
  // the page the user left it on; Help > Explain instruction on the page that
  // explains.
  const auto inspectInstruction =
      [this](std::optional<InstructionInspectorDialog::Page> page) {
        auto *view = disassembly_;
        auto *dialog = new InstructionInspectorDialog(session_, *view, page);
        showModelessDialog(dialog, view, &session_);
      };
  on(ActionId::ViewInstructionIR,
     [inspectInstruction] { inspectInstruction(std::nullopt); });
  on(ActionId::HelpInstruction, [inspectInstruction] {
    inspectInstruction(InstructionInspectorDialog::Page::Explanation);
  });
  // The IR reference explains the operation on the cursor's line of a LowIR or
  // MedIR window, with the formula written for the operands on that line; on
  // a line that holds no operation it opens on the notation of the window's
  // IR, and from anywhere else on LowIR.
  const auto explainOperation = [this] {
    QString name = QStringLiteral("lowir");
    std::optional<IRHelpRow> row;
    if (const auto *code = focusedCodeView()) {
      const auto representation = code->representation();
      if (const auto topic = irTopicOf(representation); !topic.isEmpty()) {
        name = topic;
        if (const auto line =
                parseIRLine(representation, code->text()->cursorLineText())) {
          name = line->opcode;
          row = line->row;
        }
      }
    }
    auto *view = commandView();
    auto *dialog = new IRReferenceDialog(session_, view, name, row);
    showModelessDialog(dialog, view, &session_);
  };
  on(ActionId::ViewExplainOperation, explainOperation);
  on(ActionId::HelpIRReference, explainOperation);
  on(ActionId::ViewUnwindInfo, [this] {
    const auto PC = currentAddress();
    if (!PC || !session_.loaded() || !session_.reportsUnwindFrames() ||
        focusedCodeView())
      return;
    auto *Dialog = new UnwindInfoDialog(session_.queries(), *PC, commandView());
    const auto Update = [this, Dialog] {
      Dialog->setProviderAvailable(session_.connected() && session_.loaded(),
                                   session_.reportsUnwindFrames());
    };
    connect(&session_, &Session::stateChanged, Dialog, Update);
    Update();
    showModelessDialog(Dialog, Dialog->parentWidget(), &session_);
  });
  on(ActionId::HelpX87Capabilities, [this] {
    auto *Dialog = new X87CapabilitiesDialog(session_.queries(), commandView());
    const auto Update = [this, Dialog] {
      Dialog->setProviderAvailable(session_.connected(),
                                   session_.reportsX87Capabilities());
    };
    connect(&session_, &Session::stateChanged, Dialog, Update);
    Update();
    showModelessDialog(Dialog, Dialog->parentWidget());
  });
}

void MainWindow::addAnalysisSection() {
  const auto epoch = session_.epoch();
  auto *dialog = new WrappingDialog(commandWindow());
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setWindowModality(Qt::WindowModal);
  dialog->setWindowTitle(tr("Add analysis section"));
  dialog->setWindowIcon(
      actions_.action(ActionId::EditAddAnalysisSection)->icon());
  dialog->setObjectName(QStringLiteral("addAnalysisSection"));
  auto *layout = new QVBoxLayout(dialog);
  auto *explanation = new QLabel(
      tr("Map a binary file at a virtual address in the current image. "
         "Save the project to keep it. The input binary stays unchanged."),
      dialog);
  explanation->setWordWrap(true);
  explanation->setProperty("statusLine", true);
  layout->addWidget(explanation);
  auto *form = new QFormLayout;
  form->setRowWrapPolicy(QFormLayout::WrapLongRows);
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  const auto prompt = tr("Select binary bytes");
  auto *path = new FilePathEdit(tr("Browse…"), prompt, dialog);
  path->setObjectName(QStringLiteral("sectionFile"));
  form->addRow(tr("Binary bytes:"), path);
  auto *name = new QLineEdit(QStringLiteral(".recovered"), dialog);
  name->setObjectName(QStringLiteral("sectionName"));
  form->addRow(tr("Section name:"), name);
  auto *address = new QLineEdit(dialog);
  address->setObjectName(QStringLiteral("sectionAddress"));
  address->setLayoutDirection(Qt::LeftToRight);
  address->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
  address->setPlaceholderText(QStringLiteral("0x…"));
  form->addRow(tr("Virtual address:"), address);
  auto *permissions = new QComboBox(dialog);
  permissions->addItems({QStringLiteral("r"), QStringLiteral("rw"),
                         QStringLiteral("rx"), QStringLiteral("rwx")});
  permissions->setCurrentText(QStringLiteral("rx"));
  form->addRow(tr("Permissions:"), permissions);
  auto *define =
      new QCheckBox(tr("Define a function covering these bytes"), dialog);
  define->setChecked(true);
  form->setWidget(form->rowCount(), QFormLayout::FieldRole, define);
  auto *function = new QLineEdit(QStringLiteral("recovered_function"), dialog);
  function->setObjectName(QStringLiteral("sectionFunction"));
  form->addRow(tr("Function name:"), function);
  layout->addLayout(form);
  auto *feedback = new SectionFeedback(form, dialog);
  layout->addLayout(feedback);
  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
  layout->addWidget(buttons);
  connect(path->Browse, &QToolButton::clicked, dialog, [dialog, path, prompt] {
    const auto file = QFileDialog::getOpenFileName(dialog, prompt);
    if (!file.isEmpty())
      path->setText(file);
  });
  for (auto *field : {static_cast<QLineEdit *>(path), name, address, function})
    connect(field, &QLineEdit::textChanged, feedback,
            [feedback, field] { feedback->edited(field); });
  connect(permissions, &QComboBox::currentIndexChanged, feedback,
          [feedback, permissions] { feedback->edited(permissions); });
  connect(define, &QCheckBox::toggled, feedback,
          [form, function, permissions, feedback](bool on) {
            function->setEnabled(on);
            form->labelForField(function)->setEnabled(on);
            feedback->edited(function);
            feedback->edited(permissions);
          });
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
  connect(
      buttons, &QDialogButtonBox::accepted, dialog,
      [this, dialog, epoch, path, name, address, permissions, define, function,
       feedback, buttons] {
        if (session_.epoch() != epoch || !session_.loaded()) {
          feedback->report(tr("The project changed. Open this dialog again."));
          return;
        }
        const QFileInfo file(path->text());
        if (!file.isFile())
          return feedback->report(
              Session::tr("Select an existing binary file."), path);
        if (file.size() <= 0 ||
            file.size() > ::neverd::sdk::kMaxAnalysisSectionBytes)
          return feedback->report(
              tr("File size must be between 1 byte and %1.")
                  .arg(leftToRight(locale().formattedDataSize(
                      qint64(::neverd::sdk::kMaxAnalysisSectionBytes), 0))),
              path);
        if (name->text().trimmed().isEmpty())
          return feedback->report(tr("Enter a section name."), name);
        const QString addressText = address->text().trimmed();
        bool validAddress = false;
        const auto va = addressText.mid(2).toULongLong(&validAddress, 16);
        if (!addressText.startsWith(QLatin1String("0x")) || !validAddress ||
            va == 0)
          return feedback->report(
              tr("Enter a nonzero hexadecimal address starting with 0x."),
              address);
        if (define->isChecked()) {
          if (!permissions->currentText().contains(QLatin1Char('x')))
            return feedback->report(
                tr("To define a function, select rx or rwx."), permissions);
          if (function->text().trimmed().isEmpty())
            return feedback->report(tr("Enter a function name."), function);
        }
        QJsonObject payload{
            {"schema", "neverd.analysis-section.v1"},
            {"name", name->text().trimmed()},
            {"address", QStringLiteral("0x") + QString::number(va, 16)},
            {"permissions", permissions->currentText()},
            {"path", file.absoluteFilePath()}};
        if (define->isChecked())
          payload.insert("functions", QJsonArray{QJsonObject{
                                          {"name", function->text().trimmed()},
                                          {"offset", "0x0"},
                                          {"size", file.size()}}});
        buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
        QPointer<QDialog> guard(dialog);
        session_.addAnalysisSection(
            payload,
            [this, guard, va](const QJsonObject &) {
              if (guard)
                guard->accept();
              navigate(va);
            },
            [guard, feedback, buttons](const QString &, const QString &text) {
              if (guard) {
                feedback->report(workerDiagnostic(text));
                buttons->button(QDialogButtonBox::Ok)->setEnabled(true);
              }
            });
      });
  dialog->resize(560, dialog->sizeHint().height());
  dialog->show();
}

void MainWindow::updateActions() {
  const bool loaded = session_.loaded();
  const bool location = loaded && currentAddress().has_value();
  // Compute the final state before touching QActions. Enabling every loaded
  // action and then disabling unavailable ones emits two change events on
  // every query notification, even when no command state changed. An
  // external command keeps its own state unless a rule below names it.
  std::array<std::optional<bool>, static_cast<size_t>(ActionId::Count)> states;
  const auto enable = [&](ActionId id, bool enabled) {
    states[static_cast<size_t>(id)] = enabled;
  };
  for (size_t index = 0; index < states.size(); ++index) {
    auto *action = actions_.action(static_cast<ActionId>(index));
    if (action->property("externalCommand").toBool())
      continue;
    const QString name = action->objectName();
    const bool always = name.startsWith(QStringLiteral("Options")) ||
                        name.startsWith(QStringLiteral("Windows")) ||
                        name.startsWith(QStringLiteral("Help")) ||
                        name == QLatin1String("FileNewInstance") ||
                        name == QLatin1String("FileOpen") ||
                        name == QLatin1String("FilePackageReview") ||
                        name == QLatin1String("FileLuaRecovery") ||
                        name == QLatin1String("FileJVMRecovery") ||
                        name == QLatin1String("FilePythonRecovery") ||
                        name == QLatin1String("FileCompare") ||
                        name == QLatin1String("FileLineage") ||
                        name == QLatin1String("ViewObjectInspector") ||
                        name == QLatin1String("FileExit") ||
                        name == QLatin1String("FileQuickStart") ||
                        name.startsWith(QStringLiteral("ViewZoom")) ||
                        name == QLatin1String("ViewFullScreen") ||
                        name == QLatin1String("ViewOutput") ||
                        name == QLatin1String("ViewCalculator") ||
                        name == QLatin1String("ViewConnections");
    states[index] = always || loaded;
  }
  // Keep the standalone commands and any assigned shortcuts, but never
  // let them replace the target of the workbench's inspector.
  const bool standalone = canInspectOtherFiles();
  enable(ActionId::FileObjectInspector, standalone);
  enable(ActionId::FileObjectInspectorDirectory, standalone);
  enable(ActionId::WindowsLayoutTypes, loaded);
  enable(ActionId::WindowsLayoutCompare, loaded);
  enable(ActionId::WindowsLayoutPrevious, !previousWorkspace_.panes.isEmpty());
  enable(ActionId::ViewFocusMode, !focusLayout_.isEmpty() || loaded);
  enable(ActionId::ViewUnwindInfo,
         location && !focusedCodeView() && session_.reportsUnwindFrames());
  enable(ActionId::EditExportData,
         loaded && !focusedCodeView() &&
             (hexActive_ ? hex_->byteSelection().has_value()
                         : !disassembly_->graphMode() && location));
  CodeView *code = focusedCodeView();
  enable(ActionId::JumpBack,
         loaded && (disassembly_->canGoBack() ||
                    (code && code->text()->canNavigateHelper(false))));
  enable(ActionId::JumpForward,
         loaded && (disassembly_->canGoForward() ||
                    (code && code->text()->canNavigateHelper(true))));
  // Review tabs own independent edit histories. A window shortcut must
  // never undo a native rename behind the active comparison or plan.
  const bool nativeHistory = loaded && !inReview(commandFocusWidget());
  enable(ActionId::EditUndo, nativeHistory && session_.canUndo());
  enable(ActionId::EditRedo, nativeHistory && session_.canRedo());
  // Edits other than comments, and the debug files chosen, are kept as they
  // are made; a database the user opened is written back by Save.
  enable(ActionId::FileSave, loaded && session_.dirty());
  enable(ActionId::FilePackDatabase, loaded);
  // A PE has a PDB, an ELF or Mach-O image DWARF, and any image a MAP but
  // the EVM and SBF programs, which describe themselves.
  const QString format = session_.format();
  const bool selfDescribed =
      format == QLatin1String("EVM") ||
      session_.architecture().compare(QLatin1String("sbf"),
                                      Qt::CaseInsensitive) == 0;
  // The reference explains an instruction wherever the cursor is on one, in
  // a function or not, and for the EVM and SBF programs too; the inspector
  // that shows it opens there. Its LowIR and MedIR pages need an instruction
  // of a function the engine lifts, and are all it has where the engine has
  // no reference.
  const bool onInstruction = location && !hexActive_ && !focusedCodeView() &&
                             !disassembly_->currentInstruction().empty();
  const bool explainsInstruction =
      onInstruction && session_.reportsInstructionHelp();
  const bool liftsInstruction =
      onInstruction && session_.reportsInstructionIR() &&
      InstructionInspectorDialog::liftsInstructions(session_) &&
      disassembly_->onInstruction() && currentFunction().has_value();
  enable(ActionId::ViewInstructionIR, explainsInstruction || liftsInstruction);
  enable(ActionId::HelpInstruction, explainsInstruction);
  // The IR reference explains the operations of a LowIR or MedIR window. Help
  // opens it from anywhere (HelpIRReference), where a missing reference is
  // said in its window.
  const auto *irWindow = focusedCodeView();
  enable(ActionId::ViewExplainOperation,
         irWindow && !irTopicOf(irWindow->representation()).isEmpty() &&
             session_.reportsIRHelp());
  const bool loadsDebugFile = loaded && !session_.opening();
  enable(ActionId::FileLoadPdb, loadsDebugFile &&
                                    format == QLatin1String("PE") &&
                                    session_.loadsPdbFiles());
  enable(ActionId::FileLoadDwarf, loadsDebugFile && !selfDescribed &&
                                      (format == QLatin1String("ELF") ||
                                       format == QLatin1String("Mach-O")) &&
                                      session_.loadsDwarfFiles());
  enable(ActionId::FileLoadMap,
         loadsDebugFile && !selfDescribed && session_.loadsMapFiles());
  enable(ActionId::FileLoadHeader,
         loaded && !session_.readOnly() && session_.declaresLocalTypes());
  // Signatures change analysis evidence only, which a read-only image takes
  // too.
  enable(ActionId::FileLoadBundledSignatures, loaded);
  const bool patching =
      loaded && !session_.readOnly() && session_.keepsBytePatches();
#define NEVERD_PATCH_ITEM(Id, Key, Kind) enable(ActionId::Id, patching);
#include "PatchMenu.def"
  enable(ActionId::EditPatchMenu, patching && location);
  enable(ActionId::EditPatchedBytes, loaded && session_.keepsBytePatches());
  enable(ActionId::EditPatchRewriteFunction,
         patching && session_.keepsSourcePatches() &&
             !session_.hasBytePatches() && currentFunction().has_value());
  enable(ActionId::FileProducePatchedBinary,
         loaded && session_.hasBytePatches());
  enable(ActionId::EditRename, location && !session_.readOnly());
  enable(ActionId::EditAddAnalysisSection,
         loaded && !session_.readOnly() &&
             session_.metadata().value("analysis_sections_supported").toBool());
  // A function starts where none starts yet; the one the cursor is in can
  // stop being one.
  const bool functionEdits =
      location && !session_.readOnly() && session_.keepsFunctionEdits();
  const auto function = functionEdits ? currentFunction() : std::nullopt;
  enable(ActionId::EditCreateFunction,
         functionEdits && function != currentAddress());
  // A code window's commands take the function it shows.
  const auto shown = functionEdits ? commandFunction() : std::nullopt;
  enable(ActionId::EditDeleteFunction, functionEdits && shown.has_value());
  const bool functionAttributes =
      functionEdits && session_.statesFunctionAttributes();
  enable(ActionId::EditFunction, functionAttributes && shown.has_value());
  functions_->enableCommand(ChooserCommand::Edit, functionAttributes);
  if (focusFunctions_)
    focusFunctions_->enableCommand(ChooserCommand::Edit, functionAttributes);
  const bool dataItems =
      location && !session_.readOnly() && session_.keepsDataItems();
  for (const auto id : {ActionId::EditDefineCode, ActionId::EditDefineData,
                        ActionId::EditDefineString, ActionId::EditUndefine})
    enable(id, dataItems);
  enable(ActionId::EditDefineCode, dataItems && !focusedCodeView());
  const bool operandFormats =
      location && !session_.readOnly() && session_.keepsOperandFormats();
  // A pseudocode window's numbers take the bases; offsets, signs and
  // complements are the disassembly's.
  const bool codeNumbers = code && loaded && !session_.readOnly() &&
                           CodeView::isSource(code->shownRepresentation()) &&
                           code->text()->function().has_value();
  for (const auto id : {ActionId::EditOperandNumber, ActionId::EditOperandHex,
                        ActionId::EditOperandDecimal,
                        ActionId::EditOperandBinary, ActionId::EditOperandChar})
    enable(id, code ? codeNumbers : operandFormats);
  for (const auto id :
       {ActionId::EditOperandOffset, ActionId::EditOperandNegate,
        ActionId::EditOperandInvert})
    enable(id, operandFormats && !code);
  // A structure offset is the disassembly's; a pseudocode window's
  // parameters take a type instead.
  enable(ActionId::EditOperandStruct,
         operandFormats && session_.showsStructOffsets() && !code);
  for (const auto id : {ActionId::EditMakeArray, ActionId::EditMakeAlignment})
    enable(id, location && !code && !session_.readOnly() &&
                   session_.keepsDataItems());
  enable(ActionId::EditOperandEnum,
         operandFormats && !code && session_.showsStructOffsets());
  const bool declarations =
      location && !session_.readOnly() && session_.typesFunctions();
  enable(ActionId::EditSetType,
         declarations && (globalTypeTarget().has_value() ||
                          (code ? code->text()->function().has_value()
                                : currentFunction().has_value())));
  // The stack variables are a code window's own function's; an instruction's
  // SP and operand are the disassembly's.
  enable(ActionId::EditStackFrame,
         location && !session_.readOnly() && commandFunction().has_value());
  for (const auto id : {ActionId::EditStackPointer, ActionId::EditStackOperand})
    enable(id,
           location && !session_.readOnly() && currentFunction().has_value());
  const bool variableView = code && loaded && !session_.readOnly() &&
                            code->text()->function() &&
                            (code->shownRepresentation() == "source" ||
                             code->shownRepresentation() == "c" ||
                             code->shownRepresentation() == "llvmc");
  const auto variableTarget =
      variableView ? code->text()->renameTarget() : std::nullopt;
  const bool variable = variableTarget &&
                        variableTarget->contains("variable_id") &&
                        !variableTarget->value("object").toBool();
  for (const auto id :
       {ActionId::EditSplitVariable, ActionId::EditMapVariable,
        ActionId::EditUnmapVariable, ActionId::EditUnsplitVariable})
    enable(id, variableView && variable);
  enable(ActionId::EditResetVariables, variableView);
  enable(ActionId::EditCallType, variableView && !code->text()->loading());
  enable(ActionId::EditResetCallTypes,
         variableView && !code->text()->loading());
  enable(ActionId::EditConvertToStruct,
         declarations && session_.convertsParameters() && code &&
             code->text()->function().has_value());
  enable(ActionId::EditRepeatableComment, location && !session_.readOnly());
  enable(ActionId::OptionsMemorySafetyScan,
         loaded && session_.supportsSafetyScan());
  enable(ActionId::OptionsAnalyze,
         loaded && !session_.metadata().value("analyzed").toBool());
  enable(ActionId::EditCopyLink, loaded && linkHere().has_value());
  const bool callPaths = loaded && session_.findsCallPaths();
  enable(ActionId::ViewPathfinder, callPaths);
  for (const auto id :
       {ActionId::PathfinderNewPath, ActionId::PathfinderAddWaypoint})
    enable(id, callPaths && pathfinderTarget().has_value());
  if (hasBytecode() && !session_.opening()) {
    enable(ActionId::JumpAnywhere, bytecode_->canJump());
    enable(ActionId::JumpFunction, bytecode_->hasFunctions());
    enable(ActionId::JumpBack, bytecode_->canGoBack());
    enable(ActionId::JumpForward, bytecode_->canGoForward());
    for (const auto id :
         {ActionId::FileReload, ActionId::FileClose, ActionId::EditCopy,
          ActionId::SearchInView, ActionId::JumpPseudocode,
          ActionId::JumpPreviousFunction, ActionId::JumpNextFunction,
          ActionId::ViewDisassembly, ActionId::ViewPseudocode,
          ActionId::ViewFunctions})
      enable(id, true);
  }
  for (size_t index = 0; index < states.size(); ++index)
    if (states[index])
      actions_.action(static_cast<ActionId>(index))->setEnabled(*states[index]);
}

void MainWindow::updateTitle() {
  QString shown = QStringLiteral("NeverD");
  if (hasBytecode()) {
    shown = QFileInfo(bytecode_->path()).fileName();
    setWindowTitle(QStringLiteral("NeverD - %1").arg(bytecode_->path()));
  } else if (!session_.loaded()) {
    setWindowTitle(shown);
    shown = tr("Command palette");
  } else {
    // Like a classic title bar: the database, then the input it describes.
    const QString database = session_.databasePath();
    shown = QFileInfo::exists(database) ? QFileInfo(database).fileName()
                                        : session_.fileName();
    setWindowTitle(
        QStringLiteral("NeverD - %1 %2").arg(shown, session_.projectPath()));
  }
  // The command center names the file, as Visual Studio Code's names the
  // workspace, and its tooltip carries the full title.
  if (titleBar_)
    titleBar_->setCommandCenterText(shown, windowTitle());
}

void MainWindow::updateStatusBar() {
  // Each query reply refreshes the bar; the progress reports only changes.
  progress_->update(session_.opening(), session_.loaded(),
                    session_.idleAnalysis(), session_.openingFile(),
                    session_.background());
  directionLabel_->setDirection(searchDown_);
  const QString path =
      hasBytecode()       ? QFileInfo(bytecode_->path()).absolutePath()
      : session_.loaded() ? QFileInfo(session_.filePath()).absolutePath()
                          : QDir::homePath();
  // Query notifications also refresh this bar. Filesystem capacity belongs to
  // the periodic refresh, not every queued query and reply on the UI thread.
  if (diskStatusPath_ != path || !diskStatusAge_.isValid() ||
      diskStatusAge_.hasExpired(StatusRefreshMs)) {
    if (diskStatusPath_ != path) {
      diskStatusPath_ = path;
      diskLabel_->setToolTip(
          Qt::convertFromPlainText(QDir::toNativeSeparators(path)));
    }
    diskStatusAge_.start();
    // Volume enumeration can wait on a drive. Only its result belongs on the
    // UI thread; opening a file must not wait for the capacity label.
    auto *watcher = new QFutureWatcher<qint64>(this);
    connect(watcher, &QFutureWatcher<qint64>::finished, this,
            [this, watcher, path] {
              if (diskStatusPath_ == path)
                diskLabel_->setText(
                    tr("Disk: %1 GB")
                        .arg(watcher->result() / (1024LL * 1024 * 1024)));
              watcher->deleteLater();
            });
    watcher->setFuture(QtConcurrent::run(
        [path] { return QStorageInfo(path).bytesAvailable(); }));
  }
  if (hasBytecode()) {
    fileLabel_->setFile(bytecode_->dialect() + tr(" · read-only"),
                        bytecode_->path());
    return;
  }
  if (!session_.loaded()) {
    fileLabel_->setFile({}, {});
    return;
  }
  QString displayName = session_.formatDisplayName();
  if (displayName.isEmpty())
    displayName = QStringLiteral("%1 · %2").arg(session_.architecture(),
                                                session_.format());
  const QString platform = session_.platformName();
  const QString summary = QStringLiteral("%1%2%3").arg(
      displayName,
      platform.isEmpty() ? QString() : QStringLiteral(" · ") + platform,
      session_.readOnly() ? tr(" · read-only") : QString());
  fileLabel_->setFile(summary, session_.filePath());
}

//===----------------------------------------------------------------------===//
// Commands
//===----------------------------------------------------------------------===//

void MainWindow::openFile(const QString &path) {
  startupQuickStartPending_ = false;
  if (!openKnownInput(path))
    openAskingForDebugInfo(path, {});
}

bool MainWindow::openKnownInput(const QString &path) {
  if (openSavedReview(path))
    return true;
  if (ProjectDatabase::hasState(path)) {
    openNow(path, {});
    return true;
  }
  LoadOptions options;
  options.bytecode = inputFormat(path).Bytecode;
  if (options.bytecode == BytecodeKind::None)
    return false;
  // A document goes straight to the session. An earlier file waiting for
  // a startup prompt must not take its place when the worker says hello.
  debugPromptPending_.reset();
  loaderPromptPending_.reset();
  closesWithoutFile_ = false;
  openNow(path, options);
  return true;
}

bool MainWindow::hasBytecode() const {
  return bytecode_ && bytecode_->active();
}

void MainWindow::showBytecode(const QString &path, const QJsonObject &report) {
  restoreReviewSpace();
  // Replacing one document with another reuses the panes without unloading
  // a native session. Retire the old query before showing the new text.
  if (hasBytecode() && FindDialog)
    FindDialog->reject();
  pendingCommands_.clear();
  pendingLink_.reset();
  pseudocodeAfterJump_.reset();
  disassembly_ = primaryDisassembly_;
  const bool first = !hasBytecode();
  if (first) {
    actions_.setDocumentNavigation(true);
    closeTransientDocks();
    bandWasVisible_ = !navigationToolbar_->isHidden();
    navigationToolbar_->hide();
  }
  space_.clear();
  disassembly_->setGraphMode(false);
  if (!bytecode_) {
    auto *view = codeView(CodeView::pseudocodeRepresentation());
    bytecode_ = new BytecodeView(session_, *functions_, *disassembly_, *view);
    bytecode_->addAction(actions_.action(ActionId::SearchInView));
    bytecode_->setSynchronized(synchronizeCode_);
    connect(bytecode_, &BytecodeView::notice, output_, &OutputWindow::append);
    connect(bytecode_, &BytecodeView::positionChanged,
            &session_.pluginServices(), &PluginServices::contextChanged);
    connect(
        bytecode_, &BytecodeView::paneRequested, this, [this](bool listing) {
          // A jump should not move a reader into the other reader's
          // floating window. Reopen only a genuinely closed pane.
          auto *dock = docks_.value(listing ? DisassemblyDock : PseudocodeDock);
          if (dock->isOpen())
            dock->setAsCurrentTab();
          else if (listing)
            openDock(dock);
          else
            openCodeDock(dock);
          auto *target =
              listing ? static_cast<QWidget *>(disassembly_->listing())
                      : static_cast<QWidget *>(bytecode_->code()->text());
          // A fast Return can close the jump dialog before its queued
          // activation arrives. Make this reader the last requested owner
          // even when Qt still reports it as the active window.
          raiseWorkbenchWindow(target->window());
          target->setFocus();
        });
    connect(bytecode_, &BytecodeView::historyChanged, this,
            &MainWindow::updateActions);
    connect(bytecode_, &BytecodeView::functionChanged, this, [this] {
      docks_.value(DisassemblyDock)->setTitle(bytecode_->listingTitle());
      updateActions();
      updateStatusBar();
      emit session_.pluginServices().contextChanged();
      emit codeDocumentOpened(bytecode_->code());
    });
  }
  bytecode_->showDocument(path, report);
  updateObjectInspector(true);
  session_.pluginServices().setDocumentProvider(
      [this] { return bytecode_->context(); });
  showBytecodePanes();
  updateTitle();
  updateActions();
  bytecode_->code()->text()->setFocus();
}

QFuture<bool> MainWindow::locateDocument(const QJsonObject &position) {
  if (!hasBytecode() || session_.opening())
    return QtFuture::makeReadyValueFuture(false);
  // A verified jump activates just its own tab or floating window. Reusing
  // the opening layout here would reopen Functions and raise source last.
  return bytecode_->locate(position);
}

void MainWindow::showBytecodePanes() {
  // These panes have no meaning without a native address space. Borrow the
  // current splits, but don't save the missing tabs as the user's desktop.
  const bool borrow = nativeDesktop_.isEmpty();
  auto *functions = docks_.value(FunctionsDock);
  auto *listing = docks_.value(DisassemblyDock);
  auto *source = docks_.value(PseudocodeDock);
  if (borrow) {
    nativeDesktop_ = KDDockWidgets::LayoutSaver().serializeLayout();
    docks_.value(HexDock)->forceClose();
    for (auto *chooser : std::as_const(choosers_))
      if (chooser != functions_)
        dockForView(chooser)->forceClose();
  }
  openDock(functions, KDDockWidgets::Location_OnLeft);
  openDock(listing);
  if (borrow) {
    // A custom native layout can have all three views in the same group.
    // Expose the documents together on entry, not on every method change.
    if (functions->group() == listing->group()) {
      listing->dockWidget()->addDockWidgetToContainingWindow(
          functions->dockWidget(), KDDockWidgets::Location_OnLeft,
          listing->dockWidget());
      sizeFunctionPane(functions, width());
    }
    if (source->isOpen() && (source->group() == listing->group() ||
                             source->group() == functions->group()))
      source->forceClose();
    restoredDocks_.insert(source);
  }
  openCodeDock(source);
}

void MainWindow::closeBytecode() {
  if (!hasBytecode())
    return;
  session_.pluginServices().setDocumentProvider({});
  bytecode_->closeDocument();
  actions_.setDocumentNavigation(false);
  resetWorkspaceHistory();
  primaryDisassembly_->addressSpaceChanged();
  docks_.value(DisassemblyDock)->setTitle(tr("NeverD View-A"));
  navigationToolbar_->setVisible(bandWasVisible_);
  closeDesktopPanes();
  if (restorePanes(*this, std::exchange(nativeDesktop_, {})))
    rememberDesktopPositions();
  else
    applyDefaultLayout();
}

void MainWindow::setAsksForDebugInfo(bool asks) {
  asksForDebugInfo_ = asks;
  microsoftSymbols_->setOffers(asks);
}

void MainWindow::openNow(const QString &path, const LoadOptions &options) {
  if (objectInspector_ &&
      !objectInspector_->requestTargetChange(
          this, [this, path, options] { openNow(path, options); }))
    return;
  // A cached project restores its debug choices. Missing symbols in an old
  // project are loaded explicitly through File -> Load file, not offered again.
  microsoftSymbols_->setOffers(asksForDebugInfo_ &&
                               !ProjectDatabase::hasState(path));
  // The workbench shows as the file starts to load, after any question
  // asked before the load.
  showWorkbench();
  session_.open(path, options);
}

void MainWindow::openAskingForDebugInfo(const QString &path,
                                        LoadOptions options) {
  // Whether the worker finds PDBs is known once it has started; a file named
  // on the command line can come first.  One that has stopped will say
  // nothing, and opening starts another.
  if (!session_.connected()) {
    if (session_.starting()) {
      asksBeforeShowing_ = !isVisible();
      debugPromptPending_ = {path, options};
    } else {
      openNow(path, options);
    }
    return;
  }
  asksBeforeShowing_ = !isVisible();
  // IDA asks as it makes a database, so a project keeps the answers.
  if (!asksForDebugInfo_ || options.loader == QLatin1String("plugin") ||
      ProjectDatabase::hasState(path)) {
    openNow(path, options);
    return;
  }
  openAskingForSymbols(path, options);
}

void MainWindow::openAskingForSymbols(const QString &path,
                                      LoadOptions options) {
  if (!options.symbols.isEmpty() || !session_.findsSymbolTables()) {
    openAskingForDebugFiles(path, options);
    return;
  }
  const QPointer<QWidget> owner = isVisible() ? commandWindow() : nullptr;
  session_.read(
      QStringLiteral("symbol_table_reference"), {{"path", path}}, this,
      [this, path, options, owner](const QJsonObject &payload) {
        const auto reference = payload.value("symbols").toObject();
        if (reference.isEmpty()) {
          openAskingForDebugFiles(path, options);
          return;
        }
        // A modal must run after the query delivery barrier is released.
        QTimer::singleShot(0, this, [this, path, options, reference, owner] {
          // Like the debug questions, it greets alone before the workbench
          // shows; No, Escape and closing it load the image as if stripped.
          SymbolTablePromptDialog dialog(
              reference, owner ? owner.data() : (isVisible() ? this : nullptr));
          dialog.setAttribute(Qt::WA_QuitOnClose, false);
          auto chosen = options;
          if (dialog.exec() != QDialog::Accepted)
            chosen.symbols = {{"mode", "none"}};
          openAskingForDebugFiles(path, chosen);
        });
      },
      [this, path, options](const QString &, const QString &message) {
        output_->append(tr("Could not tell whether %1 has a symbol table: %2")
                            .arg(path, workerDiagnostic(message)),
                        1);
        openAskingForDebugFiles(path, options);
      });
}

void MainWindow::openAskingForDebugFiles(const QString &path,
                                         LoadOptions options) {
  // The user's own choice of debug information stands.
  if (!options.debugInfo) {
    openNow(path, options);
    return;
  }
  // A PE names its PDB; an input that names none may carry DWARF.
  if (!options.pdb.isEmpty() || !session_.findsPdbFiles()) {
    openAskingForDwarf(path, options);
    return;
  }
  const QPointer<QWidget> owner = isVisible() ? commandWindow() : nullptr;
  session_.read(
      QStringLiteral("pdb_reference"), {{"path", path}}, this,
      [this, path, options, owner](const QJsonObject &payload) {
        const auto reference = payload.value("pdb").toObject();
        if (reference.isEmpty()) {
          openAskingForDwarf(path, options);
          return;
        }
        // A modal must run after the query delivery barrier is released.
        QTimer::singleShot(0, this, [this, path, options, reference, owner] {
          // Before the workbench shows, the question greets alone, as the
          // quick start does; closing it answers no.
          PdbPromptDialog dialog(session_, path, reference, nullptr,
                                 owner ? owner.data()
                                       : (isVisible() ? this : nullptr));
          dialog.setAttribute(Qt::WA_QuitOnClose, false);
          dialog.exec();
          auto chosen = options;
          chosen.pdb = dialog.choice();
          // A PDB outranks a MAP: the MAP is asked about only without one.
          if (chosen.pdb.contains(QStringLiteral("path")))
            openNow(path, chosen);
          else
            openAskingForMap(path, chosen);
        });
      },
      [this, path, options](const QString &, const QString &message) {
        output_->append(tr("Could not tell which PDB %1 names: %2")
                            .arg(path, workerDiagnostic(message)),
                        1);
        openNow(path, options);
      });
}

void MainWindow::openAskingForDwarf(const QString &path, LoadOptions options) {
  if (!options.dwarf.isEmpty() || !session_.findsDwarf()) {
    openAskingForMap(path, options);
    return;
  }
  const QPointer<QWidget> owner = isVisible() ? commandWindow() : nullptr;
  session_.read(
      QStringLiteral("dwarf_reference"), {{"path", path}}, this,
      [this, path, options, owner](const QJsonObject &payload) {
        const auto reference = payload.value("dwarf").toObject();
        if (reference.isEmpty()) {
          openAskingForMap(path, options);
          return;
        }
        // A modal must run after the query delivery barrier is released.
        QTimer::singleShot(0, this, [this, path, options, reference, owner] {
          // Like the PDB question, it greets alone before the workbench
          // shows; No, Escape and closing it load the input without it.
          DwarfPromptDialog dialog(
              reference, owner ? owner.data() : (isVisible() ? this : nullptr));
          dialog.setAttribute(Qt::WA_QuitOnClose, false);
          auto chosen = options;
          // DWARF outranks a MAP: the MAP is asked about only without it.
          if (dialog.exec() == QDialog::Accepted) {
            openNow(path, chosen);
            return;
          }
          chosen.dwarf = {{"mode", "none"}};
          openAskingForMap(path, chosen);
        });
      },
      [this, path, options](const QString &, const QString &message) {
        output_->append(tr("Could not tell whether %1 has DWARF: %2")
                            .arg(path, workerDiagnostic(message)),
                        1);
        openNow(path, options);
      });
}

void MainWindow::openAskingForMap(const QString &path, LoadOptions options) {
  // The questions before this one found no PDB or DWARF, or the user
  // declined it: only then does the open read the MAP beside the input.
  if (!options.map.isEmpty() || !session_.findsMapFiles()) {
    openNow(path, options);
    return;
  }
  const QPointer<QWidget> owner = isVisible() ? commandWindow() : nullptr;
  session_.read(
      QStringLiteral("map_reference"), {{"path", path}}, this,
      [this, path, options, owner](const QJsonObject &payload) {
        const auto reference = payload.value("map").toObject();
        if (reference.isEmpty()) {
          openNow(path, options);
          return;
        }
        // A modal must run after the query delivery barrier is released.
        QTimer::singleShot(0, this, [this, path, options, reference, owner] {
          // It greets alone before the workbench shows, as the others do;
          // No, Escape and closing it load the input without the MAP.
          MapPromptDialog dialog(
              reference, owner ? owner.data() : (isVisible() ? this : nullptr));
          dialog.setAttribute(Qt::WA_QuitOnClose, false);
          auto chosen = options;
          if (dialog.exec() != QDialog::Accepted)
            chosen.map = {{"mode", "none"}};
          // The open passes over a MAP of another build unless it is named.
          else if (MapPromptDialog::mismatched(reference))
            chosen.map = {{"path", reference.value("path")},
                          {"mode", "unchecked"}};
          else
            chosen.acceptedMap = reference.value("path").toString();
          openNow(path, chosen);
        });
      },
      [this, path, options](const QString &, const QString &message) {
        output_->append(tr("Could not tell whether %1 has a MAP file: %2")
                            .arg(path, workerDiagnostic(message)),
                        1);
        openNow(path, options);
      });
}

void MainWindow::openDialog() {
  startupQuickStartPending_ = false;
  if (const QString path = askForFile(commandWindow());
      !path.isEmpty() && !openElsewhere(path, true))
    chooseLoader(path);
}

void MainWindow::askHowToLoad(const QString &path) {
  // What the worker can tell of a file is known once it has started.
  if (session_.connected()) {
    closesWithoutFile_ = true;
    chooseLoader(path);
  } else if (session_.starting()) {
    closesWithoutFile_ = true;
    loaderPromptPending_ = path;
  } else {
    openNow(path, {});
  }
}

bool MainWindow::openElsewhere(const QString &path, bool askLoader) {
  if (openSavedReview(path))
    return true;
  if ((!session_.loaded() && !session_.opening() && !hasBytecode()) ||
      !QSettings().value(settings::OpenInNewInstance, true).toBool() ||
      !QFileInfo(path).isFile())
    return false;
  // A new workbench could not have the program this one holds, which reopens
  // here, or one another workbench holds, which comes forward instead.  IDA
  // starts an instance that then asks about the locked database.
  if (ProjectDatabase::sameFile(path, session_.openingFile()) ||
      (hasBytecode() && ProjectDatabase::sameFile(path, bytecode_->path())) ||
      (session_.loaded() &&
       ProjectDatabase::sameFile(path, session_.projectPath())))
    return false;
  if (const QString held =
          ProjectDatabase::lockHeldElsewhere(path, session_.filePath());
      !held.isEmpty()) {
    // This window has the focus, and hands it on.
    auto *focus = QGuiApplication::focusWindow();
    requestActivationToken(
        focus ? focus : windowHandle(), this,
        [this, path, held](const QString &token) {
          auto *watcher = new QFutureWatcher<bool>(this);
          connect(watcher, &QFutureWatcher<bool>::finished, this,
                  [this, watcher, path, held] {
                    const bool raised = watcher->result();
                    watcher->deleteLater();
                    if (raised)
                      output_->append(
                          tr("%1 is already open in another NeverD; switching "
                             "to it.")
                              .arg(QFileInfo(path).fileName()),
                          0);
                    else
                      output_->append(Session::heldMessage(path, held), 2);
                  });
          // Its own server answers on this thread, as a link's does.
          watcher->setFuture(QtConcurrent::run(
              [path, token] { return raiseWorkbenchWith(path, token); }));
        });
    return true;
  }
  QStringList arguments;
  if (askLoader)
    arguments << QStringLiteral("--ask-loader");
  if (const QString error = startWorkbench(arguments << path); !error.isEmpty())
    output_->append(tr("Cannot start a new instance: %1").arg(error), 2);
  return true;
}

QString MainWindow::askForFile(QWidget *parent) const {
  // The folder of the file the user opened, not of a working copy of it.
  const QString start =
      QFileInfo(hasBytecode() ? bytecode_->path() : session_.projectPath())
          .absolutePath();
  return QFileDialog::getOpenFileName(
      parent, tr("Open file or database"),
      start.isEmpty() ? QDir::homePath() : start,
      tr("All files (*);;NeverD databases (*.nddb)"));
}

void MainWindow::chooseLoader(const QString &path) {
  startupQuickStartPending_ = false;
  const bool closes = std::exchange(closesWithoutFile_, false);
  asksBeforeShowing_ = !isVisible();
  // A project opens as it was saved, and an engine that cannot list its
  // loaders opens files as before.
  if (openKnownInput(path))
    return;
  if (!session_.identifiesFiles()) {
    openAskingForDebugInfo(path, {});
    return;
  }
  const QPointer<QWidget> owner = isVisible() ? commandWindow() : nullptr;
  session_.read(
      QStringLiteral("identify"), {{"path", path}}, this,
      [this, path, owner, closes](const QJsonObject &payload) {
        // Before the workbench shows, the dialog greets alone, as IDA's
        // does for a file named at startup.
        LoadFileDialog dialog(path, payload.value("rows").toArray(),
                              owner ? owner.data()
                                    : (isVisible() ? this : nullptr));
        dialog.setAttribute(Qt::WA_QuitOnClose, false);
        dialog.setIndicator(
            QSettings().value(AnalysisIndicatorKey, true).toBool());
        dialog.setBinaryProcessor(
            QSettings().value(BinaryProcessorKey).toString());
        if (dialog.exec() != QDialog::Accepted || dialog.row() < 0) {
          // Started for this file alone, the workbench has no other use, as
          // IDA's new instance goes when its load dialog is cancelled.
          if (closes) {
            emit shutdownAccepted();
            return;
          }
          // Without a file to open, the workbench takes its place.
          showWorkbench();
          return;
        }
        QSettings().setValue(AnalysisIndicatorKey, dialog.indicator());
        // The processor the user picked, not one the bytes named.
        if (const auto processor = dialog.options().processor;
            dialog.options().loader == QLatin1String("binary") &&
            !processor.isEmpty() && processor != QLatin1String("auto"))
          QSettings().setValue(BinaryProcessorKey, processor);
        applyIndicator();
        openAskingForDebugInfo(path, dialog.options());
      },
      [this, path](const QString &, const QString &message) {
        output_->append(tr("Cannot determine how to load %1: %2")
                            .arg(path, workerDiagnostic(message)),
                        1);
        openFile(path);
      });
}

void MainWindow::reloadInput() {
  if (!session_.loaded())
    return;
  // A binary file is read as the processor and at the address the user
  // chose, which IDA asks for when it loads one: reloading asks again,
  // starting from the choice the file was loaded with.
  const QJsonObject load = session_.loadOptionsJson();
  if ((load.value("loader").toString() != QLatin1String("binary") &&
       load.value("loader").toString() != QLatin1String("plugin") &&
       session_.architecture() != QLatin1String("arm")) ||
      !session_.identifiesFiles()) {
    session_.reload();
    return;
  }
  const QString path = session_.filePath();
  const QPointer<QWidget> owner = commandWindow();
  const auto epoch = session_.epoch();
  session_.read(
      QStringLiteral("identify"), {{"path", path}}, this,
      [this, path, load, owner, epoch](const QJsonObject &payload) {
        if (!owner || session_.epoch() != epoch)
          return;
        LoadFileDialog dialog(path, payload.value("rows").toArray(), owner);
        dialog.setWindowTitle(tr("Reload the input file"));
        dialog.setIndicator(
            QSettings().value(AnalysisIndicatorKey, true).toBool());
        dialog.setOptions(load, session_.idleAnalysis(),
                          session_.metadata()
                              .value("debug_info")
                              .toObject()
                              .value("enabled")
                              .toBool(true));
        if (dialog.exec() != QDialog::Accepted || dialog.row() < 0)
          return;
        QSettings().setValue(AnalysisIndicatorKey, dialog.indicator());
        applyIndicator();
        session_.reload(dialog.options());
      },
      [this, epoch](const QString &, const QString &) {
        if (session_.epoch() == epoch)
          session_.reload();
      });
}

void MainWindow::loadPdb() {
  if (!session_.loaded() || !session_.loadsPdbFiles())
    return;
  microsoftSymbols_->cancel();
  const QPointer<QWidget> owner = commandWindow();
  const auto epoch = session_.epoch();
  const auto path = QFileDialog::getOpenFileName(
      owner, tr("Load PDB file"),
      QFileInfo(session_.projectPath()).absolutePath(),
      tr("PDB files (*.pdb);;All files (*)"));
  if (path.isEmpty() || !session_.loaded() || session_.epoch() != epoch)
    return;
  session_.read(
      QStringLiteral("pdb_inspect"), {{"path", path}}, this,
      [this, epoch, owner](const QJsonObject &result) {
        // A modal must run after the query delivery barrier is released.
        QTimer::singleShot(0, this, [this, epoch, owner, result] {
          if (!owner || !session_.loaded() || session_.epoch() != epoch)
            return;
          const bool verified = result.value("verified").toBool();
          if (!verified) {
            if (!result.value("supports_unverified_analysis").toBool()) {
              output_->append(
                  tr("This engine cannot use an unverified PDB for analysis"),
                  1);
              return;
            }
            const auto answer = QMessageBox::warning(
                owner, tr("Use unverified PDB for analysis"),
                tr("This PE has no PDB identity (GUID/age) to match against. "
                   "The selected PDB's machine and section layout match, "
                   "but its build cannot be verified.\n\n"
                   "Use this PDB for analysis? Its symbols, types, function "
                   "signatures and address ranges will be used as analysis "
                   "input. Choosing the wrong PDB can produce incorrect "
                   "results."),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
            if (answer != QMessageBox::Yes || !session_.loaded() ||
                session_.epoch() != epoch)
              return;
          }
          QJsonObject selection{{"path", result.value("path")},
                                {"mode", verified ? "verified" : "analysis"},
                                {"stamp", result.value("stamp")}};
          session_.loadPdb(selection);
        });
      });
}

void MainWindow::loadDwarf() {
  if (!session_.loaded() || !session_.loadsDwarfFiles())
    return;
  const auto epoch = session_.epoch();
  const auto path = QFileDialog::getOpenFileName(
      commandWindow(), tr("Load DWARF file"),
      QFileInfo(session_.projectPath()).absolutePath(),
      tr("DWARF files (*.debug *.dSYM);;All files (*)"));
  if (path.isEmpty() || !session_.loaded() || session_.epoch() != epoch)
    return;
  session_.loadDwarf({{"path", path}});
}

void MainWindow::loadMap() {
  if (!session_.loaded() || !session_.loadsMapFiles())
    return;
  const auto epoch = session_.epoch();
  const QPointer<QWidget> owner = commandWindow();
  const auto path = QFileDialog::getOpenFileName(
      owner, tr("Load MAP file"),
      QFileInfo(session_.projectPath()).absolutePath(),
      tr("MAP files (*.map);;All files (*)"));
  if (path.isEmpty() || !session_.loaded() || session_.epoch() != epoch)
    return;
  session_.read(QStringLiteral("map_inspect"), {{"path", path}}, this,
                [this, epoch, owner](const QJsonObject &facts) {
                  // A modal must run after the query delivery barrier is
                  // released.
                  QTimer::singleShot(0, this, [this, epoch, owner, facts] {
                    if (owner)
                      confirmMap(facts, epoch, owner);
                  });
                });
}

void MainWindow::loadHeader() {
  if (!session_.loaded() || session_.readOnly() ||
      !session_.declaresLocalTypes())
    return;
  const QPointer<QWidget> owner = commandWindow();
  const auto path = QFileDialog::getOpenFileName(
      owner, tr("Parse C header file"),
      QFileInfo(session_.projectPath()).absolutePath(),
      tr("C and C++ headers (*.h *.hh *.hpp *.hxx);;All files (*)"));
  if (path.isEmpty() || !session_.loaded())
    return;
  QFile file(path);
  if (file.size() > ::neverd::limits::gui::kMainWindowMaxHeaderBytes) {
    QMessageBox::warning(
        owner, tr("Parse C header file"),
        tr("%1 is larger than 4 MiB.").arg(QDir::toNativeSeparators(path)));
    return;
  }
  if (!file.open(QIODevice::ReadOnly)) {
    QMessageBox::warning(
        owner, tr("Parse C header file"),
        tr("Cannot read %1: %2")
            .arg(QDir::toNativeSeparators(path), file.errorString()));
    return;
  }
  const QString source = QString::fromUtf8(file.readAll());
  openDock(dockNamed(QString::fromLatin1(LocalTypesDock)));
  localTypes_->declareSource(QStringLiteral("c"), source,
                             tr("Parse %1").arg(QFileInfo(path).fileName()));
}

void MainWindow::confirmMap(const QJsonObject &facts, quint64 epoch,
                            QWidget *owner) {
  if (!session_.loaded() || session_.epoch() != epoch)
    return;
  QString mode = QStringLiteral("checked");
  if (MapPromptDialog::mismatched(facts)) {
    const auto answer = QMessageBox::warning(
        owner, tr("Load a MAP file of another build"),
        tr("%1\n\nLoad its names anyway? Names at the wrong addresses "
           "mislead the analysis.")
            .arg(MapPromptDialog::description(facts)),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes || !session_.loaded() ||
        session_.epoch() != epoch)
      return;
    mode = QStringLiteral("unchecked");
  }
  session_.loadMap({{"path", facts.value("path")},
                    {"mode", mode},
                    {"stamp", facts.value("stamp")}});
}

void MainWindow::applyIndicator() {
  analysisIndicator_->setVisible(
      QSettings().value(AnalysisIndicatorKey, true).toBool());
}

void MainWindow::rename() {
  if (auto *code = focusedCodeView()) {
    const auto target = code->text()->renameTarget();
    const auto function = code->text()->function();
    if (!target || !function) {
      output_->append(
          tr("Select a declared variable or an image name to rename"), 1);
      return;
    }
    const QPointer<CodeView> view = code;
    // What the window shows: a target in fast pseudocode is never one of
    // the full decompilation's.
    const auto representation = code->shownRepresentation();
    const auto sourceOptions = code->text()->sourceOptions();
    const auto epoch = session_.epoch();
    const auto valid = [this, view, function, representation, sourceOptions,
                        epoch] {
      return view && session_.epoch() == epoch &&
             view->text()->function() == function &&
             view->shownRepresentation() == representation &&
             view->text()->sourceOptions() == sourceOptions;
    };
    const auto edit = [this, view, target = *target, function = *function,
                       representation, sourceOptions, epoch,
                       valid](std::optional<Address> address) {
      if (!valid())
        return;
      const auto current = target.value("name").toString();
      if (!address)
        session_.prepareCodeName({{"address", hexAddress(function)},
                                  {"representation", representation},
                                  {"source_options", sourceOptions},
                                  {"kind", "name"},
                                  {"original", target.value("original")},
                                  {"name", target.value("original")},
                                  {"identity", target.value("identity")}},
                                 epoch);
      const auto name =
          editName(view->window(), tr("Rename"), address, current);
      if (view) {
        view->window()->activateWindow();
        view->text()->setFocus();
      }
      if (!name || !valid() || *name == current)
        return;
      if (address)
        session_.rename(*address, *name, epoch);
      else {
        const auto original = target.value("original").toString();
        session_.editCode({{"address", hexAddress(function)},
                           {"representation", representation},
                           {"source_options", sourceOptions},
                           {"kind", "name"},
                           {"original", original},
                           {"name", *name},
                           {"identity", target.value("identity")}},
                          epoch);
      }
      if (view)
        view->text()->setFocus();
    };
    if (target->value("kind").toString() == QLatin1String("local"))
      edit(std::nullopt);
    else if (const auto address = addressValue(target->value("address")))
      edit(address);
    else
      session_.read(
          QStringLiteral("resolve"), {{"query", target->value("query")}}, code,
          [this, edit, valid](const QJsonObject &result) {
            if (valid()) {
              if (const auto address = addressValue(result.value("address")))
                edit(address);
              else
                output_->append(tr("The selected name has no image address"),
                                1);
            }
          });
    return;
  }
  const auto item = currentAddress();
  const auto target = disassembly_->operandTarget();
  if (!item && !target)
    return;
  const quint64 epoch = session_.epoch();
  // A name under the cursor renames what it denotes; otherwise the item the
  // cursor is on: a function at its entry, data, or a label in code.
  const Address address = target ? *target : *item;
  const QPointer<QWidget> owner = commandWindow();
  session_.read(
      QStringLiteral("resolve"), {{"query", hexAddress(address)}}, this,
      [this, address, epoch, owner](const QJsonObject &payload) {
        if (!owner || session_.epoch() != epoch)
          return;
        const QString current = payload.value("address_name").toString();
        const auto name =
            editName(owner, tr("Rename address"), address, current);
        if (name && !name->isEmpty() && *name != current)
          session_.rename(address, *name, epoch);
      });
}

void MainWindow::comment() {
  if (auto *code = focusedCodeView()) {
    const auto target = code->text()->commentTarget();
    const auto function = code->text()->function();
    if (!target || !function) {
      output_->append(
          tr("Select a source line; expand folded code before commenting it"),
          1);
      return;
    }
    const QPointer<CodeView> view = code;
    // What the window shows, as rename() takes it.
    const auto representation = code->shownRepresentation();
    const auto sourceOptions = code->text()->sourceOptions();
    const auto epoch = session_.epoch();
    const auto edit = [this, view, target = *target, function = *function,
                       representation, sourceOptions,
                       epoch](const QString &current) {
      if (!view || session_.epoch() != epoch ||
          view->text()->function() != function ||
          view->shownRepresentation() != representation ||
          view->text()->sourceOptions() != sourceOptions)
        return;
      const auto address = addressValue(target.value("mapped_address"));
      const auto text = editComment(view->window(), current, address,
                                    target.value("line").toInt());
      if (view) {
        view->window()->activateWindow();
        view->text()->setFocus();
      }
      if (!text || !view || session_.epoch() != epoch ||
          view->text()->function() != function ||
          view->shownRepresentation() != representation ||
          view->text()->sourceOptions() != sourceOptions)
        return;
      if (address)
        session_.setComment(*address, *text, epoch);
      else {
        auto payload = target;
        payload["address"] = hexAddress(function);
        payload["representation"] = representation;
        payload["source_options"] = sourceOptions;
        payload["kind"] = "comment";
        payload["text"] = *text;
        session_.editCode(payload, epoch);
      }
      view->text()->setFocus();
    };
    if (const auto address = addressValue(target->value("mapped_address")))
      session_.read(QStringLiteral("resolve"),
                    {{"query", hexAddress(*address)}}, code,
                    [edit](const QJsonObject &result) {
                      edit(result.value("comment").toString());
                    });
    else
      edit(target->value("text").toString());
    return;
  }
  const auto address = currentAddress();
  if (!address)
    return;
  const quint64 epoch = session_.epoch();
  const QPointer<QWidget> owner = commandWindow();
  session_.read(
      QStringLiteral("resolve"), {{"query", hexAddress(*address)}}, this,
      [this, address, epoch, owner](const QJsonObject &payload) {
        if (!owner || session_.epoch() != epoch)
          return;
        const auto text =
            editComment(owner, payload.value("comment").toString(), address, 0);
        if (text)
          session_.setComment(*address, *text, epoch);
      });
}

void MainWindow::jumpAnywhere() {
  if (hasBytecode()) {
    bytecode_->jumpAnywhere(browserView());
    return;
  }
  if (!session_.loaded())
    return;
  const auto epoch = session_.epoch();
  const auto base = currentAddress();
  const QPointer<DisassemblyView> assembly = disassembly_;
  const bool hex = hexActive_;
  auto *dialog = new JumpDialog(session_, space_, base, browserView());
  dialog->setObjectName(QStringLiteral("jumpDialog"));
  connect(dialog, &QDialog::accepted, this,
          [this, dialog, epoch, base, assembly, hex] {
            if (!assembly || session_.epoch() != epoch)
              return;
            const auto text = dialog->result();
            const auto serial = ++codeNavigationSerial_;
            resolveExpression(
                session_, this, text, base,
                [this, text, epoch, serial, assembly,
                 hex](std::optional<Address> value, const QString &error) {
                  if (!assembly || session_.epoch() != epoch ||
                      serial != codeNavigationSerial_)
                    return;
                  if (!value) {
                    output_->append(
                        tr("Cannot jump to %1: %2").arg(text, error), 2);
                    return;
                  }
                  disassembly_ = assembly;
                  overview_->setGraph(assembly->graph());
                  hexActive_ = hex;
                  jump(*value);
                  (hex ? static_cast<QWidget *>(hex_) : assembly.data())
                      ->window()
                      ->activateWindow();
                });
          });
  showModelessDialog(dialog, dialog->parentWidget(), &session_);
}

void MainWindow::showCrossReferences(std::optional<Address> address, bool to) {
  if (!session_.loaded())
    return;
  const auto serial = ++codeNavigationSerial_;
  auto *view = focusedCodeView();
  if (!view) {
    showReferencesDialog(address, to, nullptr);
    return;
  }
  if (!to) {
    const auto position = view->text()->currentAddress();
    showReferencesDialog(position ? position : view->text()->function(), false,
                         view);
    return;
  }
  // A local's identity comes from the complete document; until then its
  // name could resolve as an unrelated image symbol.
  if (view->text()->loading()) {
    output_->append(
        tr("Wait for the function to finish loading before finding references"),
        1);
    return;
  }
  // A source name can denote a different function from both its source row
  // and the independent assembly cursor. Prefer its published image identity.
  const auto target = view->text()->renameTarget();
  if (target && target->value("kind").toString() == QLatin1String("local")) {
    showLocalReferences(view, *target);
    return;
  }
  if (target)
    if (const auto at = addressValue(target->value("address"))) {
      showReferencesDialog(at, to, view);
      return;
    }
  // HighC goto labels belong to this source document, not the image's symbol
  // table. Reuse the definition that double-click follows; its block can
  // differ from both the current instruction and the label row's source map.
  if (!target)
    if (const auto label =
            view->text()->addressLabel(view->text()->currentToken())) {
      showReferencesDialog(label->first, to, view);
      return;
    }
  const auto query = target && !target->value("query").toString().isEmpty()
                         ? target->value("query").toString()
                         : view->text()->currentToken();
  if (query.isEmpty()) {
    const auto position = view->text()->currentAddress();
    showReferencesDialog(position ? position : view->text()->function(), to,
                         view);
    return;
  }
  const auto epoch = session_.epoch();
  const auto function = view->text()->function();
  const auto representation = view->representation();
  const auto sourceOptions = view->text()->sourceOptions();
  const auto valid = [this, view, serial, epoch, function, representation,
                      sourceOptions] {
    return serial == codeNavigationSerial_ && epoch == session_.epoch() &&
           view->text()->function() == function &&
           view->text()->sourceOptions() == sourceOptions &&
           view->representation() == representation && view->isVisible();
  };
  session_.read(
      QStringLiteral("resolve"), {{"query", query}}, view,
      [this, view, to, valid](const QJsonObject &payload) {
        const auto address = addressValue(payload.value("address"));
        // Release the query delivery barrier before the chooser asks
        // the same dispatcher to read its reference pages.
        QTimer::singleShot(0, view, [this, view, to, valid, address] {
          if (valid())
            showReferencesDialog(address, to, view);
        });
      },
      [this, query, valid, representation](const QString &code,
                                           const QString &error) {
        if (valid() && !isMissingPseudocodeSymbol(representation, code))
          output_->append(tr("Cannot jump to %1: %2")
                              .arg(query, workerDiagnostic("resolve", error)),
                          2);
      });
}

void MainWindow::showLocalReferences(CodeView *origin,
                                     const QJsonObject &target) {
  const QPointer<CodeView> view = origin;
  auto references = view->text()->localReferences(target);
  if (references.isEmpty())
    return;
  if (LocalReferencesDialog)
    LocalReferencesDialog->reject();
  QPointer<Dock> sourceDock;
  for (auto *dock : std::as_const(docks_))
    if (dock->widget() == view) {
      sourceDock = dock;
      break;
    }
  const auto epoch = session_.epoch();
  const auto function = view->text()->function();
  const auto representation = view->representation();
  const auto version = view->text()->documentVersion();
  const auto valid = [this, view, sourceDock, epoch, function, representation,
                      version] {
    return view && sourceDock && sourceDock->isOpen() && session_.loaded() &&
           view->text()->complete() && epoch == session_.epoch() &&
           function == view->text()->function() &&
           representation == view->representation() &&
           version == view->text()->documentVersion();
  };
  // The source view survives floating/docking; its temporary top-level
  // window does not. Keep the modeless list owned by that stable view.
  auto *dialog = new QDialog(view);
  LocalReferencesDialog = dialog;
  dialog->setObjectName(QStringLiteral("localReferencesDialog"));
  dialog->setWindowTitle(
      tr("xrefs to %1").arg(target.value("name").toString()));
  dialog->setWindowIcon(icon(QStringLiteral("xrefs")));
  dialog->resize(760, 360);
  auto *layout = new QVBoxLayout(dialog);
  auto *model = new LocalReferencesModel(
      std::move(references), {tr("Line"), tr("Column"), tr("Code")}, dialog);
  auto *table = new ReportTable(dialog, model, "localReferencesTable", {2});
  table->setItemDelegateForColumn(2, new LocalReferenceCode(table, model));
  // Fit the two locations once. ResizeToContents locks their dividers.
  table->fitLeadingColumns(2);
  auto *position = new QLabel(dialog);
  position->setProperty("statusLine", true);
  connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged,
          dialog, [model, position](const QModelIndex &row) {
            position->setText(QStringLiteral("%1 / %2")
                                  .arg(row.row() + 1)
                                  .arg(model->rowCount()));
          });
  table->selectRow(0);
  // Preview inside the originating document without taking focus from the
  // list. clicked also covers clicking its already selected initial row.
  const auto preview = [view, sourceDock, model, target,
                        valid](const QModelIndex &index) {
    if (valid())
      if (const auto *reference = model->reference(index.row()))
        if (view->text()->selectLocalReference(target, *reference))
          sourceDock->setAsCurrentTab();
  };
  connect(table, &QTableView::clicked, dialog, preview);
  connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged,
          dialog, preview);
  activateOnReturn(*table);
  layout->addWidget(table);
  auto *footer = new QHBoxLayout;
  footer->addWidget(position, 1);
  footer->addWidget(jumpButtons(dialog));
  layout->addLayout(footer);
  connect(table, &QTableView::activated, dialog,
          [dialog](const QModelIndex &) { dialog->accept(); });
  connect(view->text(), &CodeText::statusChanged, dialog, [dialog, valid] {
    if (!valid())
      dialog->reject();
  });
  connect(dialog, &QDialog::accepted, dialog,
          [view, sourceDock, model, table, target, valid] {
            if (!valid())
              return;
            if (const auto *chosen =
                    model->reference(table->currentIndex().row()))
              if (view->text()->selectLocalReference(target, *chosen)) {
                sourceDock->raise();
                view->window()->activateWindow();
                view->text()->setFocus();
              }
          });
  showModelessDialog(dialog, view, &session_);
  table->setFocus();
}

void MainWindow::showReferencesDialog(std::optional<Address> address, bool to,
                                      QWidget *origin) {
  if (!address || !session_.loaded())
    return;
  const QPointer<CodeView> view = qobject_cast<CodeView *>(origin);
  const QPointer<DisassemblyView> assembly = disassembly_;
  auto *source = origin ? origin : browserView();
  const auto epoch = session_.epoch();
  const auto function = view ? view->text()->function() : std::nullopt;
  const auto representation = view ? view->representation() : QString();
  const auto version = view ? view->text()->documentVersion() : 0;
  const auto valid = [this, view, assembly, epoch, function, representation,
                      version, code = bool(view)] {
    return session_.loaded() && session_.epoch() == epoch && assembly &&
           (!code || (view && view->text()->function() == function &&
                      view->representation() == representation &&
                      view->text()->documentVersion() == version));
  };
  const int digits = session_.bitness() == 64 ? 16 : 8;
  const QString title = (to ? tr("xrefs to %1") : tr("xrefs from %1"))
                            .arg(displayAddress(*address, digits));
  auto *dialog =
      new JumpChooserDialog(session_, space_, ChooserKind::CrossReferences,
                            icon(QStringLiteral("xrefs")), source);
  dialog->setObjectName(QStringLiteral("referencesDialog"));
  dialog->setWindowTitle(title);
  dialog->resize(760, 360);
  dialog->chooser->model().setRequest(
      {{"address", hexAddress(*address)}, {"direction", to ? "to" : "from"}});
  if (view)
    connect(view->text(), &CodeText::statusChanged, dialog, [dialog, valid] {
      if (!valid())
        dialog->reject();
    });
  connect(dialog, &QDialog::accepted, this,
          [this, dialog, view, assembly, valid] {
            if (!valid())
              return;
            if (const auto chosen = dialog->chooser->currentAddress()) {
              disassembly_ = assembly;
              overview_->setGraph(assembly->graph());
              if (view) {
                for (auto *dock : std::as_const(docks_))
                  if (dock->widget() == view)
                    dock->setAsCurrentTab();
                activateCodeName(view, hexAddress(*chosen), true);
              } else {
                navigate(*chosen);
                assembly->window()->activateWindow();
                assembly->focusContent();
              }
            }
          });
  showModelessDialog(dialog, source, &session_);
}

void MainWindow::showPseudocode(const QString &representation, CodeOpen mode) {
  // Focus mode already placed its pane. A pending jump may finish after
  // the user has moved on to chat, the command line, or another layout.
  const bool preview = mode == CodeOpen::FocusPreview;
  if (preview && focusLayout_.isEmpty())
    return;
  auto *origin = mode == CodeOpen::Generate ? focusedCodeView() : nullptr;
  // A jump still loading decides the function, as it does for the graph:
  // decompile once it lands, not the function the cursor is leaving.
  if (!origin && disassembly_ &&
      (initialAddress_ || disassembly_->listing()->jumpPending())) {
    if (!pseudocodeAfterJump_)
      connect(
          disassembly_->listing(), &ListingView::jumpSettled, this,
          [this] {
            if (const auto pending = std::exchange(pseudocodeAfterJump_, {}))
              showPseudocode(pending->first, pending->second);
          },
          Qt::SingleShotConnection);
    pseudocodeAfterJump_ = std::pair{representation, mode};
    return;
  }
  const auto function = origin ? origin->text()->function() : currentFunction();
  if (!function) {
    output_->append(tr("Place the cursor inside a function to decompile it."),
                    1);
    return;
  }
  const bool selectAssemblyAddress = mode == CodeOpen::Switch;
  // F5 inside source refreshes that document, including its chosen language.
  // A different representation opens alongside it; generation from assembly
  // always gets an independent document. Tab alone reuses the last code pane.
  const bool refreshOrigin =
      origin && (origin->representation() == representation ||
                 (representation == CodeView::pseudocodeRepresentation() &&
                  CodeView::isSource(origin->representation())));
  auto *view = refreshOrigin ? origin
               : selectAssemblyAddress && tabCodeView_ &&
                       tabCodeView_->representation() == representation
                   ? tabCodeView_.data()
                   : codeView(representation, mode == CodeOpen::Generate);
  if (!preview)
    openCodeDock(dockForView(view));
  if (!refreshOrigin)
    view->setRepresentation(representation);
  // Reusing the loaded function keeps its cursor and folding state. Tab is
  // the only ordinary cursor action that selects an address in the other pane.
  if (!selectAssemblyAddress || view->text()->function() != function ||
      view->text()->interrupted())
    view->showFunction(*function, refreshOrigin);
  if (selectAssemblyAddress)
    if (const auto address = disassembly_->currentAddress())
      view->text()->selectAddress(*address);
  if (!preview) {
    view->window()->activateWindow();
    view->text()->setFocus();
  }
  emit codeDocumentOpened(view);
}

void MainWindow::openCodeDock(Dock *dock) {
  auto *assembly = dockForView(disassembly_);
  const bool restored = restoredDocks_.remove(dock);
  if (!dock->isOpen()) {
    // Subsequent documents become tabs, so generating several functions does
    // not divide the work area into ever narrower columns. Prefer the code
    // window issuing the command, including a detached window.
    Dock *anchor = nullptr;
    auto *origin = focusedCodeView();
    for (auto *candidate : std::as_const(codeDocks_))
      if (candidate != dock && candidate->isOpen()) {
        if (candidate->widget() == origin) {
          anchor = candidate;
          break;
        }
        if (!anchor && assembly &&
            candidate->QWidget::window() == assembly->QWidget::window())
          anchor = candidate;
      }
    if (anchor) {
      anchor->addDockWidgetAsTab(dock);
      openDock(dock);
      return;
    }
  }
  if (assembly && assembly->isOpen() && assembly->QWidget::window() != this &&
      (!dock->isOpen() ||
       (dock->QWidget::window() == this && !focusedCodeView()))) {
    // Keep analysis in the window the user is working in. Already open panes
    // in a separate floating workspace keep their deliberate placement.
    assembly->dockWidget()->addDockWidgetToContainingWindow(
        dock->dockWidget(), KDDockWidgets::Location_OnRight,
        assembly->dockWidget());
    const int difference = assembly->dockWidget()->sizeInLayout().width() -
                           dock->dockWidget()->sizeInLayout().width();
    dock->dockWidget()->resizeInLayout(difference / 2, 0, 0, 0);
  }
  if (!dock->isOpen()) {
    auto *functions = docks_.value(FunctionsDock);
    const int functionsWidth =
        functions && functions->isOpen()
            ? functions->dockWidget()->sizeInLayout().width()
            : 0;
    // A desktop can remember a closed code pane below the listing.
    // Place the first document beside its listing before openDock can
    // revive that slot. Subsequent closes keep the user's current split.
    if (restored && assembly && assembly->isOpen() &&
        assembly->QWidget::window() == this)
      addDockWidget(dock, KDDockWidgets::Location_OnRight, assembly);
    else
      openDock(dock, KDDockWidgets::Location_OnRight);
    if (functionsWidth) {
      // On a small screen the listing and the pseudocode share what is left.
      const int wanted = width() <= 1100
                             ? std::min(functionsWidth,
                                        std::max(MinimumFunctionsWidth,
                                                 int(width() * 0.18)))
                             : functionsWidth;
      functions->dockWidget()->resizeInLayout(
          0, 0,
          wanted - functions->dockWidget()->sizeInLayout().width(), 0);
    }
    if (assembly && assembly->QWidget::window() == this) {
      const int difference = assembly->dockWidget()->sizeInLayout().width() -
                             dock->dockWidget()->sizeInLayout().width();
      dock->dockWidget()->resizeInLayout(difference / 2, 0, 0, 0);
    }
  }
  openDock(dock, KDDockWidgets::Location_OnRight);
}

void MainWindow::toggleGraph() {
  // The initial jump waits for the address space. An immediate Space or
  // startup command belongs to that location, not the empty listing.
  if (initialAddress_) {
    restoreGraph_ = !restoreGraph_;
    return;
  }
  disassembly_->setGraphMode(!disassembly_->graphMode());
}

void MainWindow::searchBinary(const QString &kind, bool again) {
  QString &last = kind == QLatin1String("text")        ? lastTextSearch_
                  : kind == QLatin1String("immediate") ? lastImmediateSearch_
                                                       : lastByteSearch_;
  if (!again || last.isEmpty()) {
    const auto prompt = [&]() -> CommandPrompt {
      if (kind == QLatin1String("text"))
        return {tr("Text search"),
                tr("String:"),
                QStringLiteral("search_text"),
                tr("Search"),
                {}};
      if (kind == QLatin1String("immediate"))
        return {
            tr("Immediate search"), tr("Integer:"),
            QStringLiteral("search_bytes"), tr("Search"),
            tr("e.g. %1").arg(leftToRight(QStringLiteral("42 · -1 · 0x2A")))};
      return {tr("Binary search"), tr("Hex bytes:"),
              QStringLiteral("search_bytes"), tr("Search"),
              tr("e.g. %1").arg(leftToRight(QStringLiteral("48 8B 05")))};
    };
    const auto text = commandInput(commandWindow(), prompt(), last).trimmed();
    if (text.isEmpty())
      return;
    last = text;
  }
  const auto pattern = last;
  const bool backward = !searchDown_;
  const auto serial = ++searchSerial_, epoch = session_.epoch();
  const auto revision = session_.revision();
  if (searchSubscription_)
    session_.queries().unsubscribe(searchSubscription_);
  if (auto *results = choosers_.value(int(ChooserKind::SearchResults)))
    results->model().setLocalRows({});
  // A previous search can still be navigating to its first match. Use its
  // settled cursor, just as the source view does, so that completion cannot
  // invalidate the search the user has just accepted.
  const auto beginSearch = [this, kind, pattern, backward, serial, epoch,
                            revision] {
    if (serial != searchSerial_ || epoch != session_.epoch() ||
        revision != session_.revision() || !session_.loaded())
      return;
    // A listing still loading its first rows has no cursor yet: the search
    // starts from the beginning, and the cursor its rows bring is not a move
    // away from the search.
    const auto origin = currentAddress();
    const auto from = origin.value_or(0);
    auto request = std::make_shared<std::function<void(bool)>>();
    const std::weak_ptr<std::function<void(bool)>> weak = request;
    *request = [this, kind, pattern, origin, from, backward, serial, epoch,
                revision, weak](bool wrapped) {
      auto keep = weak.lock();
      if (!keep)
        return;
      QJsonObject query{{"kind", kind},
                        {"pattern", pattern},
                        {"limit", 4096},
                        {"backward", backward}};
      if (!wrapped)
        query["from"] = hexAddress(from);
      searchSubscription_ = session_.read(
          QStringLiteral("search"), query, this,
          [this, kind, pattern, serial, epoch, revision, origin, backward,
           wrapped, keep](const QJsonObject &payload) {
            if (serial != searchSerial_ || epoch != session_.epoch() ||
                revision != session_.revision() || !session_.loaded() ||
                (origin && currentAddress() != origin))
              return;
            if (payload.value("building").toBool()) {
              QTimer::singleShot(
                  ::neverd::limits::gui::
                      kMainWindowSearchBinaryBeginSearchRequestSearchSubscriptionSingleShotMilliseconds,
                  this, [keep, wrapped] { (*keep)(wrapped); });
              return;
            }
            if (payload.value("coverage").toString() == "partial")
              output_->append(
                  tr("Immediate search has undecoded ranges; results "
                     "cover decoded executable ranges only."),
                  1);
            const auto items = payload.value("items").toArray();
            if (items.isEmpty() && !wrapped) {
              (*keep)(true);
              return;
            }
            if (items.isEmpty()) {
              output_->append(tr("Search failed: %1 not found").arg(pattern),
                              1);
              return;
            }
            auto *dock = chooserDock(ChooserKind::SearchResults);
            choosers_.value(int(ChooserKind::SearchResults))
                ->model()
                .setLocalRows(items);
            openDock(dock, KDDockWidgets::Location_OnBottom);
            if (!payload.value("complete").toBool())
              output_->append(
                  tr("Showing %1 matches; use Next to continue the search.")
                      .arg(items.size()),
                  0);
            // The worker already ordered and bounded the page from this cursor.
            if (const auto address =
                    addressValue(items.first().toObject().value("address")))
              navigate(*address);
          },
          [this, serial, epoch](const QString &, const QString &message) {
            if (serial == searchSerial_ && epoch == session_.epoch())
              output_->append(workerDiagnostic(message), 2);
          });
    };
    (*request)(false);
  };
  if (disassembly_->listing()->jumpPending())
    connect(disassembly_->listing(), &ListingView::jumpSettled, this,
            beginSearch, Qt::SingleShotConnection);
  else
    beginSearch();
}

void MainWindow::queryRegister(const QString &kind) {
  if (focusedCodeView())
    return;
  const auto function = currentFunction(), address = currentAddress();
  if (!function || !address)
    return;
  const auto epoch = session_.epoch();
  const auto revision = session_.revision();
  const QPointer<QWidget> owner = commandView();
  const auto token = disassembly_->currentToken();
  QJsonObject request{{"address", hexAddress(*function)},
                      {"instruction", hexAddress(*address)},
                      {"kind", "registers"}};
  session_.read(
      "register_flow", request, this,
      [this, kind, function, address, epoch, revision, token, request,
       owner](const QJsonObject &inventory) mutable {
        const auto valid = [&] {
          return owner && session_.epoch() == epoch &&
                 session_.revision() == revision &&
                 currentFunction() == function && currentAddress() == address;
        };
        if (!valid())
          return;
        QStringList names;
        for (const auto &value : inventory.value("registers").toArray())
          names.append(value.toObject().value("name").toString());
        if (names.isEmpty()) {
          output_->append(tr("This instruction has no retained physical "
                             "register operands."),
                          1);
          return;
        }
        QString name;
        for (const auto &candidate : names)
          if (candidate.compare(token, Qt::CaseInsensitive) == 0)
            name = candidate;
        if (name.isEmpty()) {
          if (names.size() == 1)
            name = names.first();
          else {
            bool accepted = false;
            name = QInputDialog::getItem(
                owner, tr("Physical register"),
                tr("Definitions and static values are before the instruction; "
                   "uses start after it."),
                names, 0, false, &accepted);
            if (!accepted || !valid())
              return;
          }
        }
        request["kind"] = kind;
        request["register"] = name;
        session_.read(
            "register_flow", request, this,
            [this, kind, function, address, epoch, revision,
             owner](const QJsonObject &reply) {
              if (!owner || session_.epoch() != epoch ||
                  session_.revision() != revision ||
                  currentFunction() != function || currentAddress() != address)
                return;
              if (kind == "value") {
                auto *dialog = new QMessageBox(
                    QMessageBox::Information, tr("Static register value"),
                    reply.value("register").toString() + " @ " +
                        hexAddress(*address) + " (before instruction)\n" +
                        (reply.value("value").isString()
                             ? reply.value("value").toString()
                             : tr("Unknown: ") +
                                   reply.value("reason").toString()),
                    QMessageBox::Ok, owner);
                dialog->setObjectName(QStringLiteral("registerValueDialog"));
                showModelessDialog(dialog, owner, &session_);
                return;
              }
              auto items = reply.value("items").toArray();
              for (int i = 0; i < items.size(); ++i) {
                auto item = items[i].toObject();
                item["context"] = item.value("kind").toString() + ": " +
                                  item.value("context").toString() + " - " +
                                  item.value("name").toString();
                items[i] = item;
              }
              if (items.isEmpty()) {
                output_->append(
                    tr("No register flow sites within this function."), 0);
                return;
              }
              auto *dock = chooserDock(ChooserKind::SearchResults);
              choosers_.value(int(ChooserKind::SearchResults))
                  ->model()
                  .setLocalRows(items);
              openDock(dock, KDDockWidgets::Location_OnBottom);
              if (items.size() == 1 && !reply.value("unknown").toBool())
                if (auto target =
                        addressValue(items.first().toObject().value("address")))
                  navigate(*target);
            },
            [this, epoch, revision](const QString &, const QString &message) {
              if (epoch == session_.epoch() && revision == session_.revision())
                output_->append(workerDiagnostic(message), 2);
            });
      },
      [this, epoch, revision](const QString &, const QString &message) {
        if (epoch == session_.epoch() && revision == session_.revision())
          output_->append(workerDiagnostic(message), 2);
      });
}

void MainWindow::searchHighlight(bool forward) {
  const QString token = disassembly_->currentToken();
  if (!token.isEmpty())
    disassembly_->listing()->findInLoaded(token, forward);
}

void MainWindow::lockHighlight(std::optional<int> slot) {
  // The word under the cursor of the code window with the focus, else of
  // the disassembly.
  const auto *code = focusedCodeView();
  const QString word =
      code ? code->text()->cursorWord() : disassembly_->currentToken();
  auto &locks = session_.highlightLocks();
  if (slot)
    locks.toggleColor(*slot, word);
  else
    locks.toggle(word);
}

void MainWindow::stepFunction(bool forward) {
  if (hasBytecode()) {
    bytecode_->stepFunction(forward);
    return;
  }
  const auto address = currentAddress();
  if (!address)
    return;
  const auto serial = ++codeNavigationSerial_;
  const auto epoch = session_.epoch();
  auto *view = disassembly_;
  session_.read(
      QStringLiteral("functions"),
      {{"offset", 0},
       {"limit", 512},
       {"sort", "address"},
       {"descending", !forward},
       {"from", hexAddress(*address)}},
      this,
      [this, view, serial, epoch, address,
       forward](const QJsonObject &payload) {
        if (serial != codeNavigationSerial_ || epoch != session_.epoch() ||
            view != disassembly_)
          return;
        for (const auto &value : payload.value("items").toArray()) {
          const auto entry = addressValue(value.toObject().value("address"));
          if (entry && (forward ? *entry > *address : *entry < *address)) {
            navigate(*entry);
            return;
          }
        }
      });
}

void MainWindow::showAbout() {
  auto *dialog = new QDialog(this);
  dialog->setObjectName(QStringLiteral("aboutDialog"));
  auto *layout = new QVBoxLayout(dialog);
  layout->setSpacing(16);
  auto *header = new QGridLayout;
  header->setHorizontalSpacing(12);
  header->setVerticalSpacing(2);
  header->setColumnStretch(1, 1);

  auto *product = new QLabel(QStringLiteral("NeverD"), dialog);
  product->setObjectName(QStringLiteral("aboutProduct"));
  QFont font = dialog->font();
  font.setPixelSize(dialog->fontMetrics().height());
  font.setWeight(QFont::DemiBold);
  product->setFont(font);
  auto *description = new QLabel(dialog);
  description->setObjectName(QStringLiteral("aboutDescription"));
  description->setWordWrap(true);
  description->setAlignment(Qt::AlignLeading | Qt::AlignTop);

  const auto version = QCoreApplication::applicationVersion();
  const auto commit = QString::fromLatin1(neverd::GitCommit).left(12);
  const QString runtime = QStringLiteral("Qt %1 · %2 · %3")
                              .arg(QString::fromLatin1(qVersion()),
                                   QSysInfo::buildCpuArchitecture(), commit);
  auto *release = new QLabel(leftToRight(version), dialog);
  release->setObjectName(QStringLiteral("aboutVersion"));
  font.setWeight(QFont::Medium);
  release->setFont(font);
  auto *detail = new QLabel(leftToRight(runtime), dialog);
  detail->setObjectName(QStringLiteral("aboutRuntime"));
  detail->setProperty("statusLine", true);
  for (auto *line : {release, detail}) {
    line->setTextFormat(Qt::PlainText);
    line->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                  Qt::TextSelectableByKeyboard);
  }

  // Align the two pairs even when a longer translation wraps. Keep the
  // mark sized to two lines, independent of the translated description.
  auto *logo =
      new BrandLabel(product->sizeHint().height() + header->verticalSpacing() +
                         detail->sizeHint().height(),
                     dialog);
  logo->setObjectName(QStringLiteral("aboutLogo"));
  header->addWidget(logo, 0, 0, 2, 1, Qt::AlignTop);
  header->addWidget(product, 0, 1, Qt::AlignLeading);
  header->addWidget(description, 1, 1);
  header->addWidget(release, 0, 2, Qt::AlignTrailing);
  header->addWidget(detail, 1, 2, Qt::AlignTrailing | Qt::AlignTop);
  layout->addLayout(header);

  // Copy the selected text or, without a selection, the public build facts.
  auto *copy = new QShortcut(QKeySequence::Copy, dialog);
  copy->setContext(Qt::WidgetWithChildrenShortcut);
  connect(copy, &QShortcut::activated, dialog,
          [release, detail, version, runtime] {
            for (const auto *line : {release, detail}) {
              if (line->hasSelectedText()) {
                QApplication::clipboard()->setText(line->selectedText());
                return;
              }
            }
            QApplication::clipboard()->setText(
                QStringLiteral("NeverD %1\n%2").arg(version, runtime));
          });

  auto *credits = new QLabel(dialog);
  credits->setProperty("statusLine", true);
  credits->setTextFormat(Qt::RichText);
  credits->setTextInteractionFlags(Qt::TextBrowserInteraction);
  credits->setOpenExternalLinks(true);
  credits->setWordWrap(true);
  credits->setMinimumWidth(
      ::neverd::limits::gui_config::kMainWindowInputDialogWidth);
  layout->addWidget(credits);
  auto *footer = new QHBoxLayout;
  auto *repository = new QLabel(
      QStringLiteral("<a href=\"https://github.com/NeverSight/NeverD\">"
                     "github.com/NeverSight/NeverD</a>"),
      dialog);
  repository->setTextInteractionFlags(Qt::TextBrowserInteraction);
  repository->setOpenExternalLinks(true);
  footer->addWidget(repository);
  footer->addStretch();
  auto *checkUpdates = new QPushButton(tr("Check for Updates…"), dialog);
  checkUpdates->setObjectName(QStringLiteral("aboutCheckUpdates"));
  connect(checkUpdates, &QPushButton::clicked, this, [this, dialog] {
    dialog->close();
    showCheckUpdates(true);
  });
  footer->addWidget(checkUpdates);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok, dialog);
  connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
  footer->addWidget(buttons);
  layout->addLayout(footer);

  keepTranslated(*dialog, [dialog, layout, description, credits, checkUpdates] {
    checkUpdates->setText(tr("Check for Updates…"));
    dialog->setWindowTitle(tr("About NeverD"));
    description->setText(
        tr("Interactive disassembler and decompiler workbench."));
    credits->setText(
        tr("Licensed under the GNU Affero General Public "
           "License v3. Most icons are <a "
           "href=\"https://github.com/microsoft/vscode-codicons\">Codicons</a> "
           "by Microsoft, used under <a "
           "href=\"https://creativecommons.org/licenses/by/4.0/\">CC BY "
           "4.0</a>; operand formats are outlines of JetBrains Mono NL; "
           "the control chrome, quick start glyphs and the logo are "
           "NeverD's."));
    // Let longer translations use the header's preferred width before
    // measuring the wrapped text inside the custom frame.
    dialog->ensurePolished();
    layout->activate();
    const int width = layout->totalSizeHint().width();
    dialog->setFixedSize(width, layout->totalHeightForWidth(width));
  });
  auto *ok = buttons->button(QDialogButtonBox::Ok);
  ok->setDefault(true);
  ok->setFocus();

  showModelessDialog(dialog, this);
}

void MainWindow::maybeCheckUpdatesAtStartup() {
  static bool started = false;
  if (started || !autoCheckUpdates())
    return;
  started = true;
  QTimer::singleShot(0, this, [this] { showCheckUpdates(false); });
}

void MainWindow::showCheckUpdates(bool manual) {
  if (!updateDialog_) {
    updateDialog_ = new SoftwareUpdateDialog(this);
    connect(updateDialog_, &SoftwareUpdateDialog::updateAvailable, this,
            [this](const QString &releaseId) {
              updateButton_->setToolTip(releaseId);
              updateButton_->setVisible(!releaseId.isEmpty());
            });
    connect(updateDialog_, &SoftwareUpdateDialog::upToDate, updateButton_,
            &QWidget::hide);
    connect(updateDialog_, &SoftwareUpdateDialog::installRequested, this,
            &MainWindow::applyAvailableUpdate);
  }
  if (!updateDialog_->isVisible())
    updateDialog_->startCheck(manual);
  if (manual)
    showModelessDialog(updateDialog_, this);
}

void MainWindow::applyAvailableUpdate(const QString &packagePath) {
  if (update::detectInstallMode() == update::InstallMode::WindowsInstaller) {
    pendingUpdateInstallerDigest_ =
        updateDialog_ ? updateDialog_->verifiedDownloadDigest() : QString();
    const auto actual = update::sha256File(packagePath.toStdString());
    if (pendingUpdateInstallerDigest_.isEmpty() || !actual ||
        pendingUpdateInstallerDigest_.compare(QString::fromStdString(*actual),
                                              Qt::CaseInsensitive) != 0) {
      QMessageBox::warning(
          this, tr("NeverD Update"),
          tr("The downloaded installer does not match the expected SHA-256. "
             "The update was cancelled and the current installation was not "
             "changed."));
      pendingUpdatePackage_.clear();
      pendingUpdateInstallerDigest_.clear();
      return;
    }
  }
  pendingUpdatePackage_ = packagePath;
  close();
  if (isVisible())
    return;
  finishAvailableUpdate();
}

void MainWindow::finishAvailableUpdate() {
  const auto packagePath = pendingUpdatePackage_;
  pendingUpdatePackage_.clear();
  if (packagePath.isEmpty())
    return;
#ifdef Q_OS_MACOS
  QProcess harness;
  harness.start(QStringLiteral("pgrep"),
                {QStringLiteral("-f"), QStringLiteral("NeverD Harness")});
  harness.waitForFinished(3000);
  if (harness.exitCode() == 0) {
    QProcess::execute(
        QStringLiteral("osascript"),
        {QStringLiteral("-e"),
         QStringLiteral("tell application \"NeverD Harness\" to quit")});
  }
#endif
  const auto mode = update::detectInstallMode();
  if (mode == update::InstallMode::MacOSSignedPkg) {
    QDesktopServices::openUrl(QUrl::fromLocalFile(packagePath));
    QApplication::quit();
    return;
  }
  if (update::installModeUsesUpdateHelper(mode)) {
    update::PortableApplyRequest request;
    request.Mode = mode;
    request.ArchivePath = packagePath.toStdString();
    if (mode == update::InstallMode::WindowsInstaller) {
      request.ArchiveSha256 = pendingUpdateInstallerDigest_.toStdString();
      pendingUpdateInstallerDigest_.clear();
    } else {
      request.ArchiveSha256 =
          update::sha256File(request.ArchivePath).value_or(std::string());
    }
    request.InstallRoot = update::portableInstallRoot(
        QCoreApplication::applicationFilePath().toStdString());
    request.HelperDirectory = update::defaultUpdateCacheDirectory();
    request.GuiPid = QCoreApplication::applicationPid();
#ifdef Q_OS_MACOS
    request.RelaunchPath = request.InstallRoot;
    if (request.RelaunchPath.size() < 10 ||
        request.RelaunchPath.compare(request.RelaunchPath.size() - 10, 10,
                                     "NeverD.app") != 0)
      request.RelaunchPath += "/NeverD.app";
#elif defined(Q_OS_WIN)
    request.RelaunchPath = request.InstallRoot + "\\bin\\neverd-gui.exe";
#else
    request.RelaunchPath = request.InstallRoot + "/bin/neverd-gui";
#endif
    std::string error;
    const auto helper = update::writePortableApplyHelper(request, &error);
    bool started = false;
    if (helper) {
      const auto plan = update::planPortableApply(request, &error);
      if (plan && !plan->LaunchCommand.empty()) {
        QStringList arguments;
        for (std::size_t i = 1; i < plan->LaunchCommand.size(); ++i)
          arguments.append(QString::fromStdString(plan->LaunchCommand[i]));
        started = QProcess::startDetached(
            QString::fromStdString(plan->LaunchCommand.front()), arguments);
      }
    }
    if (mode == update::InstallMode::WindowsInstaller && !started) {
      QMessageBox::warning(
          nullptr, tr("NeverD Update"),
          tr("Could not start the NeverD update: %1\nThe current installation "
             "was not changed.")
              .arg(QString::fromStdString(
                  error.empty() ? "cannot launch the update helper" : error)));
    }
  }
  QApplication::quit();
}

void MainWindow::showStringOptions() {
  const QPointer<QWidget> owner = commandWindow();
  const auto epoch = session_.epoch();
  const auto failed = [this](const QString &, const QString &message) {
    output_->append(tr("String options are unavailable: %1")
                        .arg(workerDiagnostic("string_options", message)),
                    2);
  };
  session_.read(
      QStringLiteral("string_encodings"), {}, this,
      [this, failed, owner, epoch](const QJsonObject &encodings) {
        if (!owner || session_.epoch() != epoch)
          return;
        session_.read(
            QStringLiteral("string_options"), {}, this,
            [this, encodings, owner, epoch](const QJsonObject &current) {
              if (owner && session_.epoch() == epoch)
                stringOptionsDialog(encodings.value("items").toArray(), current,
                                    owner);
            },
            failed);
      },
      failed);
}

void MainWindow::stringOptionsDialog(const QJsonArray &encodings,
                                     const QJsonObject &current,
                                     QWidget *owner) {
  QDialog dialog(owner);
  dialog.setObjectName(QStringLiteral("stringOptionsDialog"));
  dialog.setWindowTitle(tr("String literals"));
  auto *form = new QFormLayout(&dialog);
  form->setSizeConstraint(QLayout::SetMinimumSize);
  QStringList chosen;
  for (const auto &name : current.value("encodings").toArray())
    chosen.append(name.toString());
  QVector<QPair<QString, QCheckBox *>> boxes;
  // Code pages: those searched by default together, and the one preferred.
  QStringList common, commonSpellings;
  auto *preferred = new QComboBox(&dialog);
  preferred->setObjectName(QStringLiteral("stringPreferredPage"));
  preferred->addItem(tr("None"), QString());
  for (const auto &value : encodings) {
    const auto encoding = value.toObject();
    const auto name = encoding.value("name").toString();
    const auto spelling = encoding.value("spelling").toString();
    if (encoding.value("legacy").toBool()) {
      preferred->addItem(spelling.isEmpty() ? name : spelling, name);
      if (current.value("preferred").toString() == name)
        preferred->setCurrentIndex(preferred->count() - 1);
      if (encoding.value("default").toBool()) {
        common.append(name);
        commonSpellings.append(spelling.isEmpty() ? name : spelling);
      }
      continue;
    }
    // Plain ASCII has no listing spelling of its own.
    // Each encoding is a row of the form, the first beside the label: one
    // field holding them all had the label centered on its first lines, below
    // the box it names.
    auto *box = new QCheckBox(
        spelling.isEmpty() ? QStringLiteral("ASCII") : spelling, &dialog);
    box->setChecked(chosen.contains(name));
    if (boxes.isEmpty()) {
      form->addRow(tr("Encodings:"), box);
      // A localized caption may use a taller script than the encoding
      // names. Center the first check mark on the caption in that case.
      box->setMinimumHeight(form->labelForField(box)->sizeHint().height());
    } else
      form->setWidget(form->rowCount(), QFormLayout::FieldRole, box);
    boxes.append({name, box});
  }
  auto *detect = new QCheckBox(tr("Detect common code pages"), &dialog);
  detect->setObjectName(QStringLiteral("stringCommonPages"));
  detect->setChecked(
      !common.isEmpty() &&
      std::all_of(common.begin(), common.end(),
                  [&](const QString &name) { return chosen.contains(name); }));
  detect->setToolTip(tr("Also read C strings that are not UTF-8 in %1, when "
                        "the code pages of only one script read them as text")
                         .arg(commonSpellings.join(QStringLiteral(", "))));
  preferred->setToolTip(tr("Try this code page first for C strings that are "
                           "not UTF-8; it wins when other code pages read "
                           "them too"));
  if (preferred->count() > 1) {
    // The popup is as wide as the field. Its inset and scroll bar used to
    // leave room only for "windo…-1250" and similar abbreviated names.
    if (preferred->count() > preferred->maxVisibleItems()) {
      auto *choices = preferred->view();
      choices->ensurePolished();
      preferred->setMinimumWidth(
          preferred->sizeHint().width() +
          choices->verticalScrollBar()->sizeHint().width());
    }
    if (!common.isEmpty())
      form->addRow(tr("Code pages:"), detect);
    else
      detect->hide();
    form->addRow(tr("Preferred code page:"), preferred);
  } else {
    detect->hide();
    preferred->hide();
  }
  auto *length = new QSpinBox(&dialog);
  length->setRange(1, ::neverd::limits::gui::kMainWindowMaxStringMinLength);
  length->setValue(
      current.value("min_length")
          .toInt(::neverd::limits::gui::kMainWindowDefaultStringMinLength));
  length->setToolTip(
      tr("Display columns: a wide East Asian character counts two"));
  length->setObjectName(QStringLiteral("stringMinimumLength"));
  auto *units = new QLabel(&dialog);
  units->setObjectName(QStringLiteral("stringColumnExamples"));
  units->setProperty("statusLine", true);
  units->setTextFormat(Qt::PlainText);
  units->setText(
      tr("Columns: %1").arg(leftToRight(QStringLiteral("A = 1  ·  中 = 2"))));
  length->setAccessibleDescription(length->toolTip());
  auto *minimum = new QHBoxLayout;
  minimum->addWidget(length, 1);
  minimum->addWidget(units);
  auto *caption = new QLabel(tr("Minimum length:"), &dialog);
  caption->setBuddy(length);
  form->addRow(caption, minimum);

  auto *summary = new QHBoxLayout;
  auto *glyph = new IconLabel({}, &dialog);
  auto *status = new QLabel(&dialog);
  status->setTextFormat(Qt::PlainText);
  status->setObjectName(QStringLiteral("stringEncodingSummary"));
  status->setProperty("statusLine", true);
  summary->addWidget(glyph);
  summary->addWidget(status, 1);
  form->addRow(summary);
  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  form->addRow(buttons);
  const auto update = [&] {
    QStringList labels;
    for (const auto &[name, box] : boxes)
      if (box->isChecked())
        labels.append(box->text());
    const auto count = labels.size();
    if (detect->isChecked())
      labels.append(commonSpellings);
    // Giving a common page priority changes the order, not how many
    // distinct pages are enabled.
    if (preferred->currentIndex() > 0 &&
        !(detect->isChecked() &&
          common.contains(preferred->currentData().toString())))
      labels.append(preferred->currentText());
    const bool valid = !labels.isEmpty();
    auto *ok = buttons->button(QDialogButtonBox::Ok);
    ok->setEnabled(valid);
    glyph->setIcon(icon(valid ? QStringLiteral("strings")
                              : QStringLiteral("message_warning")));
    status->setToolTip(labels.join(QStringLiteral(", ")));
    if (!valid)
      status->setText(preferred->count() > 1
                          ? tr("Select an encoding or a code page.")
                          : tr("Select an encoding."));
    else if (preferred->count() > 1)
      status->setText(tr("Encodings: %1  ·  Code pages: %2")
                          .arg(count)
                          .arg(labels.size() - count));
    else
      status->setText(tr("Encodings: %1").arg(count));
    setStatusTone(*status, valid ? QString() : QStringLiteral("miss"));
    ok->setAccessibleDescription(valid ? QString() : status->text());
  };
  for (auto &box : boxes)
    connect(box.second, &QCheckBox::toggled, &dialog, update);
  connect(detect, &QCheckBox::toggled, &dialog, update);
  connect(preferred, &QComboBox::currentIndexChanged, &dialog, update);
  update();
  connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  if (dialog.exec() != QDialog::Accepted)
    return;
  QStringList names;
  for (auto &box : boxes)
    if (box.second->isChecked())
      names.append(box.first);
  if (detect->isChecked())
    names.append(common);
  // A preferred code page alone searches only it.
  const auto page = preferred->currentData().toString();
  if (names.isEmpty())
    names.append(page);
  session_.setStringOptions(names, page, length->value());
}

QWidget *MainWindow::commandFocusWidget() const {
  if (contextMenuFocus_ && !QApplication::activeModalWidget())
    return contextMenuFocus_;
  return QApplication::focusWidget();
}

QWidget *MainWindow::commandView() const {
  if (auto *focus = commandFocusWidget())
    for (auto *dock : docks_)
      if (dock == focus || dock->isAncestorOf(focus))
        return dock->widget();
  if (auto *active = QApplication::activeWindow())
    for (auto *dock : docks_)
      if (dock->QWidget::window() == active && dock->isFocused())
        return dock->widget();
  return const_cast<MainWindow *>(this);
}

QWidget *MainWindow::browserView() const {
  auto *view = commandView();
  // Commands from a document belong there. From menus and tool panes,
  // use the visible tab of the reading area, not the narrow sidebar.
  if (view != this && !isToolPane(view))
    return view;
  auto *anchor = subviewAnchor();
  if (!anchor || anchor->QWidget::window() != view->window())
    return view;
  if (anchor->widget()->isVisible())
    return anchor->widget();
  for (auto *dock : docks_)
    if (dock->group() == anchor->group() && dock->widget()->isVisible())
      return dock->widget();
  return view;
}

QWidget *MainWindow::raiseWorkspace() {
  // External requests have no focused command widget. In focus mode the
  // workbench surface is the workspace that covers the original window.
  return raiseWorkbenchWindow(focusSidebar_ ? focusSidebar_->window() : this);
}

QWidget *MainWindow::commandWindow() const {
  if (auto *focus = commandFocusWidget())
    for (auto *dock : docks_)
      if (dock == focus || dock->isAncestorOf(focus))
        return dock->QWidget::window();
  // Activating a window shortcut may briefly leave the focus widget null.
  // Keep its active floating owner instead of falling back behind it.
  if (auto *active = QApplication::activeWindow())
    for (auto *dock : docks_)
      if (dock->QWidget::window() == active)
        return active;
  return const_cast<MainWindow *>(this);
}

void MainWindow::exportData() {
  const auto range = hexActive_ ? hex_->byteSelection()
                                : disassembly_->listing()->byteSelection();
  if (!range || focusedCodeView())
    return;
  auto *dialog = new ExportDataDialog(session_, range->first, range->second,
                                      commandView());
  showModelessDialog(dialog, dialog->parentWidget(), &session_);
}

void MainWindow::copySelection() {
  // The view holding the focus copies its selection: any code view, a
  // chooser's rows, the hex view's bytes or a text field; the disassembly
  // otherwise.
  for (QWidget *widget = commandFocusWidget(); widget;
       widget = widget->parentWidget()) {
    if (auto *field = qobject_cast<QLineEdit *>(widget)) {
      field->copy();
      return;
    }
    if (auto *log = qobject_cast<QPlainTextEdit *>(widget)) {
      log->copy();
      return;
    }
    if (auto *code = qobject_cast<CodeText *>(widget)) {
      // Blank space leaves the clipboard as it was, as in IDA.
      if (const QString text = code->copyText(); !text.isEmpty())
        QApplication::clipboard()->setText(text);
      return;
    }
    if (auto *document = qobject_cast<BytecodeView *>(widget)) {
      if (const auto name = document->selectedFunction(); !name.isEmpty())
        QApplication::clipboard()->setText(name);
      return;
    }
    if (auto *chooser = qobject_cast<ChooserView *>(widget)) {
      QApplication::clipboard()->setText(chooser->selectedText());
      return;
    }
    if (auto *hex = qobject_cast<HexView *>(widget)) {
      hex->copySelection();
      return;
    }
  }
  if (const QString text = disassembly_->copyText(); !text.isEmpty())
    QApplication::clipboard()->setText(text);
}

void MainWindow::chooseLocation(ChooserKind kind, ActionId command) {
  const auto epoch = session_.epoch();
  const QPointer<DisassemblyView> assembly = disassembly_;
  const QPointer<CodeView> code = lastCodeView_;
  const bool hex = hexActive_;
  auto *dialog = new JumpChooserDialog(
      session_, space_, kind, actions_.action(command)->icon(), browserView());
  dialog->setObjectName(QStringLiteral("locationChooser"));
  dialog->setWindowTitle(commandTitle(actions_.action(command)->text()));
  dialog->resize(::neverd::limits::gui_config::kLocationChooserDialogSize);
  dialog->setSizeGripEnabled(true);
  auto *view = dialog->chooser;
  view->setObjectName(QStringLiteral("locationChooserView"));
  view->table()->setSelectionMode(QAbstractItemView::SingleSelection);
  view->model().reload();
  // Include all eight sections and the frame that polish adds. Leave the
  // chooser resizable and use the scroll bar on a genuinely narrow screen.
  if (kind == ChooserKind::Segments) {
    dialog->ensurePolished();
    auto *table = view->table();
    const auto margins =
        dialog->layout()->contentsMargins() + dialog->contentsMargins();
    const int width = table->header()->length() + margins.left() +
                      margins.right() + 2 * table->frameWidth() +
                      table->verticalScrollBar()->sizeHint().width();
    dialog->resize(std::min(std::max(width, dialog->width()),
                            dialog->screen()->availableGeometry().width()),
                   dialog->height());
  }
  connect(dialog, &QDialog::accepted, this,
          [this, view, assembly, code, hex, epoch, kind] {
            if (!assembly || session_.epoch() != epoch)
              return;
            if (const auto target = view->currentAddress()) {
              disassembly_ = assembly;
              overview_->setGraph(assembly->graph());
              lastCodeView_ = code;
              hexActive_ = hex;
              if (kind == ChooserKind::Functions) {
                if (code)
                  for (auto *dock : std::as_const(docks_))
                    if (dock->widget() == code)
                      dock->setAsCurrentTab();
                activateFunction(*target);
              } else {
                jump(*target);
              }
            }
          });
  showModelessDialog(dialog, dialog->parentWidget(), &session_);
}

void MainWindow::showShortcuts() {
  auto *dialog = new WrappingDialog(commandView());
  dialog->setObjectName(QStringLiteral("shortcutsDialog"));
  dialog->setWindowIcon(actions_.action(ActionId::OptionsShortcuts)->icon());
  dialog->setWindowTitle(tr("Shortcuts"));
  dialog->resize(::neverd::limits::gui_config::kShortcutsDialogSize);
  dialog->setSizeGripEnabled(true);
  auto *layout = new QVBoxLayout(dialog);
  auto *filter = makeFilterEdit(dialog);
  filter->setObjectName(QStringLiteral("shortcutsFilter"));
  filter->setPlaceholderText(tr("Filter by action, shortcut or scope"));
  filter->setAccessibleName(filter->placeholderText());
  auto *assigned = new QCheckBox(tr("Assigned only"), dialog);
  assigned->setObjectName(QStringLiteral("shortcutsAssignedOnly"));
  auto *filters = new FlowLayout;
  filters->addWidget(filter);
  filters->addWidget(assigned);
  filters->setAlignment(assigned, Qt::AlignTrailing);
  layout->addLayout(filters);
  auto *tree = new ShortcutList(dialog);
  tree->setObjectName(QStringLiteral("shortcutsList"));
  tree->setProperty("readPanel", true);
  tree->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  tree->setHeaderLabels({tr("Action"), tr("Shortcut"), tr("Scope")});
  tree->setRootIsDecorated(false);
  tree->setUniformRowHeights(true);
  tree->setItemDelegate(new ShortcutDelegate(tree));
  auto *titles = new SecondaryTextDelegate(std::nullopt, tree);
  tree->setItemDelegateForColumn(0, titles);
  navigateFromFilter(*filter, *tree);
  // The first item fixes the uniform height, including style sheet padding.
  tree->ensurePolished();
  // An entry without an icon keeps the icon's room, so every name lines up.
  const int iconSize =
      tree->style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, tree);
  QPixmap blank(iconSize, iconSize);
  blank.fill(Qt::transparent);
  const QIcon noIcon(blank);
  const auto add = [&](const QString &text, const QList<QKeySequence> &keys,
                       const QString &scope, const QIcon &icon,
                       const QString &sourceTitle = {}) {
    auto *item = new QTreeWidgetItem(tree);
    item->setIcon(0, icon.isNull() ? noIcon : icon);
    item->setText(0, withoutMnemonic(text));
    item->setData(0, ShortcutDelegate::SourceTitleRole, sourceTitle);
    const auto labels = shortcutLabels(keys);
    item->setText(1, labels.isEmpty() ? tr("Unassigned")
                                      : labels.join(QStringLiteral(", ")));
    if (labels.isEmpty())
      item->setData(1, ShortcutDelegate::UnassignedRole, true);
    else
      item->setData(1, ShortcutDelegate::LabelsRole, labels);
    // Keep all alternatives available even after narrowing the column.
    item->setToolTip(1, labels.isEmpty() ? item->text(1)
                                         : leftToRight(item->text(1)));
    item->setText(2, scope);
    item->setData(1, Qt::UserRole,
                  QStringList{item->text(0), sourceTitle, item->text(1),
                              shortcutHint(keys, QKeySequence::PortableText),
                              scope}
                      .join(QLatin1Char(' ')));
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    return item;
  };
  for (auto *action : actions_.allActions()) {
    auto *item =
        add(action->text(), action->shortcuts(),
            actions_.viewActions().contains(action) ? tr("Analysis views")
                                                    : tr("Workbench"),
            action->icon(), action->property("sourceTitle").toString());
    item->setData(0, Qt::UserRole, action->objectName());
    item->setToolTip(0, action->statusTip());
  }
  add(actions_.action(ActionId::EditFunction)->text(),
      {ChooserView::commandKey(ChooserCommand::Edit)}, tr("Functions"),
      icon(QStringLiteral("function_edit")));
  add(tr("Quick filter"), {QKeySequence(QKeySequence::Find)}, tr("Lists"),
      icon(QStringLiteral("filter")));
  add(tr("Add types…"), {LocalTypesView::commandKey(TypesCommand::Add)},
      tr("Local Types"), icon(QStringLiteral("local_types_add")));
  add(tr("Edit type…"), {LocalTypesView::commandKey(TypesCommand::Edit)},
      tr("Local Types"), icon(QStringLiteral("local_types_edit")));
  add(tr("Delete types…"), {LocalTypesView::commandKey(TypesCommand::Delete)},
      tr("Local Types"), icon(QStringLiteral("local_types_delete")));
  tree->sortItems(0, Qt::AscendingOrder);
  // Measure all bindings once. Keep both dividers draggable and respect
  // manual widths even when a search leaves just one short key.
  auto *header = tree->header();
  header->setStretchLastSection(false);
  header->resizeSections(QHeaderView::ResizeToContents);
  for (int column : {1, 2})
    tree->setColumnWidth(column, std::max(header->defaultSectionSize(),
                                          tree->columnWidth(column)));
  layout->addWidget(tree, 1);
  auto *empty = emptyStateLabel(*tree, ChooserView::tr("No results"),
                                icon(QStringLiteral("keyboard")));
  auto *count = new QLabel(dialog);
  count->setObjectName(QStringLiteral("shortcutsCount"));
  count->setProperty("statusLine", true);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
  // Do not let the button box expand between the count and Close.
  buttons->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
  auto *note = new QLabel(
      tr("List commands take priority while their list has focus."), dialog);
  note->setObjectName(QStringLiteral("shortcutsNote"));
  note->setProperty("statusLine", true);
  note->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  note->setWordWrap(true);
  // Give a long explanation the full row before squeezing it between
  // the window edge and the count. Keep the count beside Close.
  auto *footer = new FlowLayout;
  footer->addWidget(note);
  auto *actions = new QHBoxLayout;
  actions->addWidget(count);
  actions->addWidget(buttons);
  footer->addLayout(actions);
  footer->setAlignment(actions, Qt::AlignTrailing);
  layout->addLayout(footer);

  const auto applyFilter = [filter, assigned, tree, titles, empty, count] {
    const auto words =
        filter->text().simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    titles->setSearchWords(words);
    // The same visible rows can match different parts of their titles.
    tree->viewport()->update();
    const int total = tree->topLevelItemCount();
    QTreeWidgetItem *first = nullptr;
    int visible = 0;
    for (int row = 0; row < total; ++row) {
      auto *item = tree->topLevelItem(row);
      const bool matches =
          (!assigned->isChecked() ||
           !item->data(1, ShortcutDelegate::UnassignedRole).toBool()) &&
          matchesCommand(words, item->data(1, Qt::UserRole).toString());
      item->setHidden(!matches);
      if (!matches)
        continue;
      const auto source =
          item->data(0, ShortcutDelegate::SourceTitleRole).toString();
      item->setData(0, SecondaryTextDelegate::SearchAliasRole,
                    commandAlias(words, item->text(0), source));
      if (!first)
        first = item;
      ++visible;
    }
    if (!tree->currentItem() || tree->currentItem()->isHidden())
      tree->setCurrentItem(first);
    else if (!tree->viewport()->rect().intersects(
                 tree->visualItemRect(tree->currentItem())))
      // Clearing a filter can restore hundreds of rows above the match.
      tree->scrollToItem(tree->currentItem(),
                         QAbstractItemView::PositionAtCenter);
    empty->setVisible(!visible);
    count->setText(QStringLiteral("%1 / %2").arg(visible).arg(total));
  };
  connect(filter, &QLineEdit::textChanged, dialog, applyFilter);
  connect(assigned, &QCheckBox::toggled, dialog, applyFilter);
  applyFilter();
  // Close would otherwise be the default, and Return in the filter press it;
  // it keeps the accent, as the way on from a list that is only read.
  leaveWithoutDefaultButton(*dialog);
  showAsMainAction(*buttons->button(QDialogButtonBox::Close));
  dialog->ensurePolished();
  fitCommandRows(*dialog, *tree, header->sizeHint().height());
  filter->setFocus();
  showModelessDialog(dialog, dialog->parentWidget());
}

void MainWindow::showCommandPalette() {
  auto *owner = commandView();
  const QPointer<QWidget> focus = commandFocusWidget();
  // A click on the title bar's command center drops the palette from it, as
  // Visual Studio Code's does.  A key opens it over the pane its commands act
  // on, which also serves focus mode, whose caption has no command center.
  auto *dialog =
      new CommandPaletteDialog(owner, Qt::Popup | Qt::FramelessWindowHint);
  QWidget *center =
      titleBar_ ? titleBar_->commandPaletteAnchor(*dialog) : nullptr;
  dialog->setObjectName(QStringLiteral("commandPalette"));
  dialog->setAttribute(Qt::WA_TranslucentBackground);
  dialog->setWindowTitle(tr("Command palette"));
  const QSize size = ::neverd::limits::gui_config::kCommandPaletteSize;
  dialog->resize(center ? std::max(size.width(), center->width())
                        : size.width(),
                 size.height());
  auto *layout = new QVBoxLayout(dialog);
  constexpr int inset =
      ::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing;
  layout->setContentsMargins(inset, inset, inset, inset);
  auto *filter = makeFilterEdit(dialog);
  filter->setPlaceholderText(tr("Type a command"));
  filter->setAccessibleName(dialog->windowTitle());
  auto *list = dialog->commands;
  navigateFromFilter(*filter, *list);
  activateOnReturn(*list);
  // Shortcuts line up at the right of their commands.
  auto *titles = new SecondaryTextDelegate(
      std::nullopt, list, SecondaryTextDelegate::Hint::Shortcut,
      SecondaryTextDelegate::Priority::Title);
  list->setItemDelegate(titles);
  layout->addWidget(filter);
  layout->addWidget(list, 1);
  auto *footer = new QHBoxLayout;
  footer->setContentsMargins(inset, 0, inset, 0);
  auto *description = new ElidedLabel(dialog);
  description->setObjectName(QStringLiteral("commandDescription"));
  description->setProperty("statusLine", true);
  auto *position = new QLabel(dialog);
  position->setObjectName(QStringLiteral("commandPosition"));
  position->setProperty("statusLine", true);
  footer->addWidget(description, 1);
  footer->addWidget(position);
  layout->addLayout(footer);
  connect(list, &QListWidget::currentRowChanged, dialog,
          [list, description, position](int row) {
            auto *item = list->item(row);
            description->setFullText(item ? item->statusTip() : QString());
            position->setText(
                item ? QStringLiteral("%1 / %2").arg(row + 1).arg(list->count())
                     : QString());
          });
  auto *empty = emptyStateLabel(*list, ChooserView::tr("No results"),
                                icon(QStringLiteral("search_text")));
  list->viewport()->layout()->setContentsMargins(0, 0, 0, 0);
  const auto populate = [=, this](const QString &text) {
    list->clear();
    const auto query = text.simplified();
    const auto words = query.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    titles->setSearchWords(words);
    int exact = -1;
    for (auto *action : actions_.allActions()) {
      if (!action->isEnabled())
        continue;
      const QString label = withoutMnemonic(action->text());
      const auto keys = action->shortcuts();
      const auto labels = shortcutLabels(keys);
      const auto source = action->property("sourceTitle").toString();
      if (!words.isEmpty()) {
        QStringList fields{label, source, labels.join(QStringLiteral(", ")),
                           shortcutHint(keys, QKeySequence::PortableText)};
        // A tab and its command need not have the same title: "Hex view"
        // is opened by "Hex dump". Search descriptions for phrases, but
        // don't flood a one-word search with incidental matches.
        if (words.size() > 1)
          fields << action->statusTip()
                 << action->property("sourceTip").toString();
        if (!matchesCommand(words, fields.join(QLatin1Char(' '))))
          continue;
        if (exact < 0 && fields.contains(query, Qt::CaseInsensitive))
          exact = list->count();
      }
      auto *item = new QListWidgetItem(action->icon(), label, list);
      item->setStatusTip(action->statusTip());
      item->setData(SecondaryTextDelegate::SecondaryTextRole, labels);
      item->setData(SecondaryTextDelegate::SearchAliasRole,
                    commandAlias(words, label, source));
      item->setData(Qt::UserRole, action->objectName());
    }
    const bool found = list->count() > 0;
    if (found)
      list->setCurrentRow(std::max(0, exact));
    // Center the empty state in all the space below the field, including
    // the area normally reserved for the selected command's status.
    description->setVisible(found);
    position->setVisible(found);
    empty->setVisible(!found);
  };
  // Apply the row padding before selecting the first result. Otherwise
  // the list can cache the unstyled row positions until the next query.
  dialog->ensurePolished();
  populate({});
  const int fixed = fitCommandRows(*dialog, *list);
  // Keep the field anchored. Short result sets should uncover the
  // document below the popup, without resizing the Shortcuts window.
  const int row = list->sizeHintForRow(0);
  const int full = dialog->height();
  // The scroll area's default minimum (several scrollbar extents) leaves
  // an empty band after a single hit. One full row also fits "No results".
  if (row > 0)
    list->setMinimumHeight(row);
  connect(filter, &QLineEdit::textChanged, dialog, [=](const QString &text) {
    populate(text);
    if (row > 0)
      dialog->resize(dialog->width(),
                     std::min(full, fixed + row * std::max(1, list->count())));
  });
  connect(filter, &QLineEdit::returnPressed, dialog, [dialog, list] {
    if (list->currentItem())
      dialog->accept();
  });
  connect(list, &QListWidget::itemActivated, dialog, &QDialog::accept);
  if (center) {
    QRect place(
        QPoint(center->mapToGlobal(QPoint(center->width() / 2, 0)).x() -
                   dialog->width() / 2,
               titleBar_->mapToGlobal(QPoint(0, titleBar_->height())).y()),
        dialog->size());
    if (const QScreen *screen = center->screen()) {
      const QRect area = screen->availableGeometry();
      place.moveLeft(
          std::clamp(place.left(), area.left(),
                     std::max(area.left(), area.right() + 1 - place.width())));
    }
    dialog->move(place.topLeft());
  } else {
    dialog->move(owner->mapToGlobal(owner->rect().center()) -
                 dialog->rect().center());
  }
  connect(dialog, &QDialog::accepted, this, [this, list, focus] {
    if (!list->currentItem())
      return;
    const QString id = list->currentItem()->data(Qt::UserRole).toString();
    // Release the popup grab before a command opens another dialog. The
    // command still belongs to the analysis widget that opened the palette.
    QTimer::singleShot(0, this, [this, id, focus] {
      QScopedValueRollback<QPointer<QWidget>> context(contextMenuFocus_, focus);
      for (auto *action : actions_.allActions())
        if (action->objectName() == id && action->isEnabled()) {
          lastPaletteCommand_ = id;
          action->trigger();
          return;
        }
    });
  });
  showModelessDialog(dialog, owner, &session_);
  filter->setFocus();
}

void MainWindow::exportSupportFiles(const QString &text, const QString &path) {
  // As the CLI's --support-dir writes them: the engine's own copies, which
  // match the C it wrote.
  const auto files = neverd::sdk::supportNoteFiles(text.toStdString());
  if (files.empty())
    return;
  QJsonArray names;
  for (const auto &file : files)
    names.append(QString::fromStdString(file));
  const auto directory = QFileInfo(path).absoluteDir();
  session_.read(
      QStringLiteral("support_files"), {{"names", names}}, this,
      [this, directory, names](const QJsonObject &payload) {
        for (const auto &value : payload.value("files").toArray()) {
          const auto file = value.toObject();
          const auto name = file.value("name").toString();
          // Only a file the note names, by its plain name, beside the C.
          if (!names.contains(name) || QFileInfo(name).fileName() != name) {
            output_->append(
                tr("Could not write the C support files: %1").arg(name), 2);
            return;
          }
          const auto target = directory.filePath(name);
          QSaveFile out(target);
          const auto bytes = file.value("text").toString().toUtf8();
          if (!out.open(QIODevice::WriteOnly) ||
              out.write(bytes) != bytes.size() || !out.commit()) {
            output_->append(tr("Cannot write %1").arg(target), 2);
            return;
          }
          output_->append(tr("Wrote %1").arg(target), 0);
        }
      },
      [this](const QString &, const QString &message) {
        output_->append(tr("Could not write the C support files: %1")
                            .arg(workerDiagnostic(message)),
                        2);
      });
}

void MainWindow::exportCurrent(bool pseudocode) {
  // The pseudocode keeps the language its window shows.
  auto *pseudocodeView = pseudocode ? focusedCodeView() : nullptr;
  const auto function =
      pseudocodeView ? pseudocodeView->text()->function() : currentFunction();
  if (!function)
    return;
  if (pseudocode && (!pseudocodeView ||
                     !CodeView::isSource(pseudocodeView->representation())))
    pseudocodeView = codeView(CodeView::pseudocodeRepresentation());
  const QString language =
      pseudocodeView ? pseudocodeView->text()->language() : QString();
  const QString suffix =
      !pseudocode                         ? QStringLiteral(".lst")
      : language == QLatin1String("rust") ? QStringLiteral(".rs")
      : language == QLatin1String("go")   ? QStringLiteral(".go")
                                          : QStringLiteral(".c");
  const auto path = QFileDialog::getSaveFileName(
      commandWindow(),
      pseudocode ? tr("Create source file") : tr("Create LST file"),
      QFileInfo(session_.filePath()).completeBaseName() + suffix);
  if (path.isEmpty())
    return;
  if (pseudocode) {
    // A private document pins this export to its requested function. The pane
    // may still hold preceding source, be hidden, or move while pages arrive.
    auto *document = new CodeText(session_, this);
    const auto epoch = session_.epoch();
    const auto revision = session_.revision();
    const auto finished = std::make_shared<bool>(false);
    const auto retire = [document, finished] {
      if (std::exchange(*finished, true))
        return;
      document->cancel();
      document->deleteLater();
    };
    connect(&session_, &Session::unloaded, document, retire);
    connect(&session_, &Session::revisionChanged, document, retire);
    connect(
        document, &CodeText::statusChanged, document,
        [this, path, document, function, epoch, revision, finished, retire] {
          if (*finished || document->loading())
            return;
          if (!session_.loaded() || session_.epoch() != epoch ||
              session_.revision() != revision ||
              document->function() != function || !document->complete() ||
              document->allText().isEmpty()) {
            output_->append(
                tr("Could not export source: %1").arg(document->status()), 2);
            retire();
            return;
          }
          QSaveFile file(path);
          const auto contents =
              (document->allText() + QLatin1Char('\n')).toUtf8();
          if (!file.open(QIODevice::WriteOnly) ||
              file.write(contents) != contents.size() || !file.commit()) {
            output_->append(tr("Cannot write %1").arg(path), 2);
          } else {
            output_->append(tr("Wrote %1").arg(path), 0);
            exportSupportFiles(document->allText(), path);
          }
          retire();
        });
    const auto options = pseudocodeView->text()->function() == function
                             ? pseudocodeView->text()->sourceOptions()
                             : pseudocodeView->text()->defaultSourceOptions();
    document->load(*function, pseudocodeView->representation(), options);
    return;
  }
  session_.read(
      QStringLiteral("listing"),
      {{"address", hexAddress(*function)}, {"before", 0}, {"after", 2000}},
      this, [this, path, function](const QJsonObject &payload) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
          output_->append(tr("Cannot write %1").arg(path), 2);
          return;
        }
        QTextStream stream(&file);
        for (const auto &value : payload.value("lines").toArray()) {
          const auto line = value.toObject();
          const auto fn = addressValue(line.value("function_address"));
          if (line.value("kind").toString() == QLatin1String("insn") &&
              fn != function)
            break;
          stream << line.value("prefix").toString() << ' '
                 << line.value("text").toString() << '\n';
        }
        output_->append(tr("Wrote %1").arg(path), 0);
      });
}

void MainWindow::runCommand(const QString &command, const QString &argument) {
  if (command == QLatin1String("xrefs")) {
    if (argument.isEmpty())
      showCrossReferences(currentAddress(), true);
    else
      resolveExpression(
          session_, this, argument, currentAddress(),
          [this](std::optional<Address> value, const QString &error) {
            if (value)
              showCrossReferences(value, true);
            else
              output_->append(error, 2);
          });
  } else if (command == QLatin1String("rename")) {
    if (const auto function = currentFunction();
        function && !argument.isEmpty())
      session_.rename(*function, argument);
  } else if (command == QLatin1String("comment")) {
    if (const auto address = currentAddress())
      session_.setComment(*address, argument);
  } else if (command == QLatin1String("decompile")) {
    if (argument.isEmpty()) {
      showPseudocode(CodeView::pseudocodeRepresentation(), CodeOpen::Generate);
    } else {
      resolveExpression(
          session_, this, argument, currentAddress(),
          [this](std::optional<Address> value, const QString &error) {
            if (!value) {
              output_->append(error, 2);
              return;
            }
            navigate(*value);
            showPseudocode(CodeView::pseudocodeRepresentation(),
                           CodeOpen::Generate);
          });
    }
  } else if (command == QLatin1String("find")) {
    QString pattern = argument;
    const bool text = pattern.startsWith(QLatin1Char('"'));
    if (text)
      pattern =
          pattern.mid(1).chopped(pattern.endsWith(QLatin1Char('"')) ? 1 : 0);
    (text ? lastTextSearch_ : lastByteSearch_) = pattern;
    searchBinary(text ? QStringLiteral("text") : QStringLiteral("bytes"), true);
  } else if (command == QLatin1String("analyze")) {
    session_.analyzeWholeProgram();
  } else if (command == QLatin1String("save")) {
    session_.save();
  } else if (command == QLatin1String("graph")) {
    toggleGraph();
  } else if (command == QLatin1String("hex")) {
    actions_.action(ActionId::ViewHex)->trigger();
  } else if (command == QLatin1String("strref")) {
    actions_.action(ActionId::SearchStringReferences)->trigger();
    if (!argument.isEmpty())
      choosers_.value(int(ChooserKind::StringReferences))
          ->setFilterText(argument);
  } else if (command == QLatin1String("types")) {
    actions_.action(ActionId::ViewLocalTypes)->trigger();
    if (!argument.isEmpty())
      localTypes_->showType(argument);
  }
}

void MainWindow::contextMenu(const QPoint &globalPosition) {
  // A popup can take the keyboard focus before its action fires. Keep the
  // invoking view as the command target; modal dialogs still use their own
  // fields. Nested menus restore the enclosing menu's context.
  const QPointer<MainWindow> window = this;
  const QPointer<QWidget> previous = contextMenuFocus_;
  const auto restore = qScopeGuard([window, previous] {
    if (window) {
      window->contextMenuFocus_ = previous;
      window->updateActions();
    }
  });
  auto *origin = qobject_cast<QWidget *>(sender());
  contextMenuFocus_ = origin ? origin : commandFocusWidget();
  // The click moved the cursor: the commands act where it is now.
  updateActions();
  QMenu menu(commandWindow());
  const auto addSynchronization = [this](QMenu *display) {
    // Hex-Rays' Synchronize with: the code and the disassembly follow each
    // other's cursor, or browse apart with Tab to cross over.
    auto *follow = display->addAction(icon(QStringLiteral("sync")),
                                      tr("Synchronize with disassembly"));
    follow->setObjectName(QStringLiteral("codeSynchronize"));
    follow->setCheckable(true);
    follow->setChecked(synchronizeCode_);
    connect(follow, &QAction::toggled, this, [this](bool enabled) {
      synchronizeCode_ = enabled;
      if (bytecode_)
        bytecode_->setSynchronized(enabled);
      QSettings().setValue(SynchronizeCodeKey, enabled);
    });
  };
  if (hasBytecode()) {
    menu.addAction(actions_.action(ActionId::EditCopy));
    menu.addAction(actions_.action(ActionId::SearchInView));
    menu.addSeparator();
    menu.addAction(actions_.action(ActionId::JumpAnywhere));
    menu.addAction(actions_.action(ActionId::JumpFunction));
    menu.addAction(actions_.action(ActionId::JumpPseudocode));
    addSynchronization(&menu);
    menu.exec(globalPosition);
    return;
  }
  plugins_->populateContextMenu(menu);
  menu.setObjectName(QStringLiteral("analysisContextMenu"));
  auto *code = focusedCodeView();
  if (code)
    addNumberActions(menu, code);
  menu.addAction(actions_.action(ActionId::JumpOperand));
  QMenu *references = &menu;
  if (code) {
    // Tab goes to the row's instruction and takes the focus there.
    auto *jump = actions_.action(ActionId::JumpPseudocode);
    auto *cross =
        menu.addAction(icon(QStringLiteral("jump_disassembly")),
                       tr("Jump to disassembly") + QLatin1Char('\t') +
                           jump->shortcut().toString(QKeySequence::NativeText));
    cross->setObjectName(QStringLiteral("codeJumpDisassembly"));
    connect(cross, &QAction::triggered, jump, &QAction::trigger);
    const auto *action = actions_.action(ActionId::ViewCrossReferences);
    references = menu.addMenu(action->icon(), commandTitle(action->text()));
    references->setObjectName(QStringLiteral("codeReferences"));
  }
  for (const auto id : {ActionId::JumpXrefOperand, ActionId::JumpXrefsTo,
                        ActionId::JumpXrefsFrom})
    references->addAction(actions_.action(id));
  // One entry for what is known of the instruction: what it does and the
  // LowIR and MedIR operations it becomes.
  if (auto *inspect = actions_.action(ActionId::ViewInstructionIR);
      inspect->isEnabled())
    menu.addAction(inspect);
  // A LowIR or MedIR window has operations where the disassembly has
  // instructions, and the IR reference explains them the same way.
  if (auto *explain = actions_.action(ActionId::ViewExplainOperation);
      explain->isEnabled())
    menu.addAction(explain);

  // A code window puts the common edits and clipboard commands before
  // the tools. The disassembly keeps its groups of instruction and data edits.
  const auto addEdits = [&] {
    menu.addAction(actions_.action(ActionId::EditRename));
    if (!code)
      menu.addAction(actions_.action(ActionId::EditExportData));
    if (auto *type = actions_.action(ActionId::EditSetType); type->isEnabled())
      menu.addAction(type);
    if (auto *convert = actions_.action(ActionId::EditConvertToStruct);
        code && convert->isEnabled()) {
      const auto target = code->text()->renameTarget();
      if (target && target->contains(QStringLiteral("parameter")))
        menu.addAction(convert);
    }
    menu.addAction(actions_.action(ActionId::EditRepeatableComment));
    menu.addAction(actions_.action(ActionId::EditBookmark));
  };
  const auto addCopy = [&] {
    menu.addAction(actions_.action(ActionId::EditCopy));
    menu.addAction(actions_.action(ActionId::EditCopyAddress));
    menu.addAction(actions_.action(ActionId::EditCopyLink));
  };
  if (code) {
    menu.addSeparator();
    addEdits();
    menu.addSeparator();
    addCopy();
    auto *all = menu.addAction(icon(QStringLiteral("select_all")),
                               tr("Select &all") + QLatin1Char('\t') +
                                   QKeySequence(QKeySequence::SelectAll)
                                       .toString(QKeySequence::NativeText));
    all->setObjectName(QStringLiteral("codeSelectAll"));
    connect(all, &QAction::triggered, code->text(), &CodeText::selectAll);
    menu.addSeparator();
    addCodeTools(menu);
  } else {
    for (const auto id : {ActionId::EditFunction, ActionId::EditStackFrame})
      if (auto *action = actions_.action(id); action->isEnabled())
        menu.addAction(action);
    if (auto *pointer = actions_.action(ActionId::EditStackPointer);
        pointer->isEnabled() && disassembly_->onInstruction())
      menu.addAction(pointer);
  }
  // IDA's Pathfinding: the function under the cursor joins the call path,
  // or starts a new one.
  if (auto *add = actions_.action(ActionId::PathfinderAddWaypoint);
      add->isEnabled()) {
    auto *pathfinding =
        menu.addMenu(icon(QStringLiteral("pathfinder")), tr("Pathfinding"));
    pathfinding->setObjectName(QStringLiteral("pathfindingMenu"));
    pathfinding->addAction(add);
    pathfinding->addAction(actions_.action(ActionId::PathfinderNewPath));
  }
  if (!code)
    menu.addSeparator();
  if (session_.keepsBytePatches()) {
    auto *patch = menu.addMenu(icon(QStringLiteral("patch")), tr("Patch"));
    preparePatchMenu(patch);
  }

  if (!code) {
    addEdits();
    addDisassemblyEdits(menu);
  }

  QMenu *display = &menu;
  if (code) {
    code->addOptimizationMenu(menu);
    display = menu.addMenu(icon(QStringLiteral("text_view")),
                           actions_.menu(QStringLiteral("View"))->title());
    display->setObjectName(QStringLiteral("codeViewMenu"));
    CodeText *text = code->text();
    addSynchronization(display);
    if (text->hasPrelude()) {
      const bool folded = text->preludeFolded();
      auto *declarations = display->addAction(
          icon(folded ? QStringLiteral("expand") : QStringLiteral("collapse")),
          folded ? tr("Expand declarations") : tr("Collapse declarations"));
      declarations->setStatusTip(
          tr("Show or hide the includes and declarations before the function "
             "(Keypad + / Keypad -)"));
      connect(declarations, &QAction::triggered, text,
              [text, folded] { text->setPreludeFolded(!folded); });
    }
    if (text->foldableCount() > 0) {
      const bool folded = text->libraryFolded();
      auto *library =
          display->addAction(icon(QStringLiteral("function_library")),
                             folded ? tr("Expand library operations")
                                    : tr("Collapse library operations"));
      connect(library, &QAction::triggered, text,
              [text, folded] { text->setFolded(!folded); });
    }
  }
  display->addSeparator();
  display->addAction(actions_.action(ActionId::ViewToggleGraph));
  if (!code)
    display->addAction(actions_.action(ActionId::JumpPseudocode));
  for (const auto id : {ActionId::ViewPseudocode, ActionId::ViewMedIR})
    display->addAction(actions_.action(id));
  if (!code) {
    menu.addSeparator();
    addCopy();
  }
  display->addSeparator();
  display->addAction(actions_.action(ActionId::OptionsFont));
  menu.exec(globalPosition);
}

// Keep deletion and function-wide resets below the ordinary edits. A
// read-only view or a representation without these edits gets no empty group.
void MainWindow::addCodeTools(QMenu &menu) {
  const auto enabled = [this](std::initializer_list<ActionId> ids) {
    QList<QAction *> result;
    for (const auto id : ids)
      if (auto *action = actions_.action(id); action->isEnabled())
        result.append(action);
    return result;
  };
  const auto addGroup = [&](const QString &name, const QIcon &image,
                            const QString &title, const QList<QAction *> &edits,
                            const QList<QAction *> &resets) {
    if (edits.isEmpty() && resets.isEmpty())
      return;
    auto *group = menu.addMenu(image, title);
    group->setObjectName(name);
    group->addActions(edits);
    if (!edits.isEmpty() && !resets.isEmpty())
      group->addSeparator();
    group->addActions(resets);
  };
  const auto *functions = actions_.menu(QStringLiteral("EditFunctions"));
  addGroup(QStringLiteral("codeFunctions"), functions->icon(),
           functions->title(),
           enabled({ActionId::EditFunction, ActionId::EditStackFrame}),
           enabled({ActionId::EditDeleteFunction}));
  addGroup(
      QStringLiteral("codeVariables"), icon(QStringLiteral("local_types")),
      tr("Variables and calls"),
      enabled({ActionId::EditSplitVariable, ActionId::EditMapVariable,
               ActionId::EditUnmapVariable, ActionId::EditUnsplitVariable,
               ActionId::EditCallType}),
      enabled({ActionId::EditResetVariables, ActionId::EditResetCallTypes}));
}

void MainWindow::addDisassemblyEdits(QMenu &menu) {
  // IDA offers the operand's structure offset after its rename.
  if (auto *structure = actions_.action(ActionId::EditOperandStruct);
      structure->isEnabled())
    menu.addAction(structure);
  // An instruction's other operand forms, as the Edit menu's Operand type
  // lists them.
  if (const auto *forms = actions_.menu(QStringLiteral("EditOperandType"));
      forms && disassembly_->onInstruction()) {
    QMenu *operand = nullptr;
    for (auto *action : forms->actions()) {
      if (action->isSeparator()) {
        if (operand)
          operand->addSeparator();
      } else if (action->isEnabled() && !menu.actions().contains(action)) {
        if (!operand) {
          operand = menu.addMenu(forms->icon(), forms->title());
          operand->setObjectName(QStringLiteral("operandTypeMenu"));
        }
        operand->addAction(action);
      }
    }
  }
  for (const auto id :
       {ActionId::EditCreateFunction, ActionId::EditDeleteFunction,
        ActionId::EditDefineCode, ActionId::EditDefineData,
        ActionId::EditDefineString, ActionId::EditUndefine})
    if (auto *action = actions_.action(id); action->isEnabled())
      menu.addAction(action);
  if (disassembly_->onData())
    for (const auto id : {ActionId::EditMakeArray, ActionId::EditMakeAlignment})
      if (auto *action = actions_.action(id); action->isEnabled())
        menu.addAction(action);
}

void MainWindow::functionsMenu(ChooserView *view, const QPoint &position) {
  auto *table = view->table();
  // A row's commands run on its function; below the rows, the menu has only
  // the list's own.
  std::optional<Address> entry;
  if (const QModelIndex row = table->indexAt(position); row.isValid()) {
    table->setCurrentIndex(row);
    entry = view->currentAddress();
    if (!entry)
      return;
  }
  const QPointer<MainWindow> window = this;
  const QPointer<QWidget> previous = contextMenuFocus_;
  const auto restore = qScopeGuard([window, previous] {
    if (window) {
      window->contextMenuFocus_ = previous;
      window->updateActions();
    }
  });
  contextMenuFocus_ = table;
  QMenu menu(table->window());
  menu.setObjectName(QStringLiteral("functionsContextMenu"));
  if (entry) {
    plugins_->populateContextMenu(menu);
    // The commands of the disassembly's, run on the row's function.
    auto *edit = actions_.action(ActionId::EditFunction);
    auto *rowEdit = menu.addAction(edit->icon(), edit->text());
    rowEdit->setShortcut(ChooserView::commandKey(ChooserCommand::Edit));
    rowEdit->setShortcutContext(Qt::WidgetShortcut);
    rowEdit->setShortcutVisibleInContextMenu(true);
    rowEdit->setEnabled(!session_.readOnly() && session_.keepsFunctionEdits() &&
                        session_.statesFunctionAttributes());
    connect(rowEdit, &QAction::triggered, this,
            [this, entry = *entry] { editFunction(entry); });
    auto *remove = actions_.action(ActionId::EditDeleteFunction);
    auto *rowRemove = menu.addAction(remove->icon(), remove->text());
    rowRemove->setEnabled(!session_.readOnly() &&
                          session_.keepsFunctionEdits());
    connect(rowRemove, &QAction::triggered, this,
            [this, entry = *entry] { session_.deleteFunction(entry); });
    // The row's function joins the call path, or starts a new one.
    if (session_.findsCallPaths()) {
      menu.addSeparator();
      for (const auto id :
           {ActionId::PathfinderAddWaypoint, ActionId::PathfinderNewPath}) {
        auto *command = actions_.action(id);
        auto *row = menu.addAction(command->icon(), command->text());
        connect(row, &QAction::triggered, this, [this, id, entry = *entry] {
          PathfinderView *pathfinder = pathfinderForWaypoint();
          if (id == ActionId::PathfinderNewPath)
            pathfinder->startPath(entry);
          else
            pathfinder->addWaypoint(entry);
        });
      }
    }
    menu.addSeparator();
  }
  // Signatures name the listed functions, from the bundled tree.
  menu.addAction(actions_.action(ActionId::FileLoadBundledSignatures));
  menu.exec(table->viewport()->mapToGlobal(position));
}

void MainWindow::chooseStructOffset() {
  // Pseudocode windows keep their keys.
  if (focusedCodeView() || !session_.showsStructOffsets())
    return;
  const auto address = currentAddress();
  if (!address)
    return;
  QJsonObject query{{"address", hexAddress(*address)}};
  if (const auto function = currentFunction())
    query.insert(QStringLiteral("function"), hexAddress(*function));
  if (const auto operand = disassembly_->currentOperand())
    query.insert(QStringLiteral("operand"), *operand);
  // The edit goes to the session the dialog was opened for.
  const auto epoch = session_.epoch();
  TypePickerDialog dialog(session_, query, {}, commandWindow());
  if (dialog.exec() != QDialog::Accepted || session_.epoch() != epoch)
    return;
  session_.formatOperandStruct(*address, dialog.operand(), dialog.typeName(),
                               dialog.delta(), dialog.others(), epoch);
}

std::optional<Address> MainWindow::globalTypeTarget() const {
  if (const auto *view = focusedCodeView()) {
    if (const auto target = view->text()->renameTarget();
        target && target->value(QStringLiteral("object")).toBool())
      return addressValue(target->value(QStringLiteral("address")));
    return std::nullopt;
  }
  if (disassembly_->onData())
    return disassembly_->currentItem();
  if (const auto target = disassembly_->operandTarget())
    if (const auto *region = space_.regionOf(*target); region && !region->exec)
      return target;
  if (const auto item = disassembly_->currentItem())
    if (const auto *region = space_.regionOf(*item); region && !region->exec)
      return item;
  return std::nullopt;
}

void MainWindow::setType() {
  if (session_.readOnly() || !session_.typesFunctions())
    return;
  // The parameter under a pseudocode cursor, else the function the cursor
  // is in, as Y types a variable or the function in IDA.
  const QPointer<CodeView> view = focusedCodeView();
  std::optional<Address> function;
  std::optional<int> parameter;
  QString name;
  QJsonObject variable;
  const auto object = globalTypeTarget();
  if (object) {
    function = object;
    variable = {{"address", hexAddress(*object)},
                {"object_address", hexAddress(*object)}};
  } else if (view) {
    function = view->text()->function();
    if (const auto target = view->text()->renameTarget();
        target && target->contains(QStringLiteral("parameter"))) {
      parameter = target->value(QStringLiteral("parameter")).toInt();
      name = target->value(QStringLiteral("name")).toString();
    } else if (target && (target->contains(QStringLiteral("variable_id")) ||
                          target->value(QStringLiteral("object")).toBool() ||
                          target->value(QStringLiteral("kind")).toString() ==
                              QStringLiteral("local"))) {
      if (!target->contains(QStringLiteral("variable_id"))) {
        output_->append(
            tr("The engine cannot identify this source variable unambiguously"),
            1);
        return;
      }
      name = target->value(QStringLiteral("name")).toString();
      variable = {{"address", hexAddress(*function)},
                  {"representation", view->text()->representation()},
                  {"source_options", view->text()->sourceOptions()},
                  {"variable_id", target->value(QStringLiteral("variable_id"))},
                  {"snapshot", target->value(QStringLiteral("snapshot"))}};
    }
  } else {
    function = currentFunction();
  }
  if (!function) {
    output_->append(tr("Put the cursor on a global object or in a function to "
                       "set its type"),
                    1);
    return;
  }
  if (name.isEmpty())
    name = displayAddress(*function);
  const auto epoch = session_.epoch();
  // What the dialog states, a replica renders: it starts on it as the user
  // types.
  if (!object)
    session_.prepareFunctionRead(*function);
  SetTypeDialog dialog(session_, *function, parameter, name, commandWindow(),
                       variable);
  const bool accepted = dialog.exec() == QDialog::Accepted;
  if (view) {
    view->window()->activateWindow();
    view->text()->setFocus();
  }
  if (!accepted || session_.epoch() != epoch)
    return;
  if (!variable.isEmpty()) {
    variable.insert(QStringLiteral("kind"), QStringLiteral("type"));
    variable.insert(QStringLiteral("reset"), dialog.resets());
    if (!dialog.resets())
      variable.insert(QStringLiteral("type"), dialog.declaration());
    session_.editCode(variable, epoch);
    return;
  }
  session_.editFunction(
      *function,
      {{"type", dialog.resets() ? QJsonValue(QJsonValue::Null)
                                : QJsonValue(dialog.declaration())}},
      epoch);
}

void MainWindow::editDataPresentation(const QString &kind) {
  const auto address = currentAddress();
  if (!address || focusedCodeView() || session_.readOnly())
    return;
  const auto epoch = session_.epoch();
  const auto revision = session_.revision();
  const auto operand = disassembly_->currentOperand();
  DataPresentationDialog dialog(commandWindow());
  dialog.setObjectName("dataPresentationDialog");
  dialog.setWindowTitle(kind == "array"       ? tr("Make array")
                        : kind == "alignment" ? tr("Make alignment")
                                              : tr("Enum operand"));
  auto *layout = new QVBoxLayout(&dialog);
  auto *identity = new QWidget(&dialog);
  auto *heading = new QHBoxLayout(identity);
  heading->setContentsMargins(0, 0, 0, 0);
  const auto glyph = icon(kind == "array"       ? QStringLiteral("data_item")
                          : kind == "alignment" ? QStringLiteral("jump_segment")
                                                : QStringLiteral("type_enum"));
  heading->addWidget(new IconLabel(glyph, identity));
  auto *target = new QLabel(hexAddress(*address), identity);
  target->setObjectName("dataPresentationAddress");
  target->setAccessibleName(tr("Address: %1").arg(target->text()));
  target->setFont(Theme::instance().codeFont());
  target->setLayoutDirection(Qt::LeftToRight);
  target->setTextInteractionFlags(Qt::TextSelectableByMouse);
  heading->addWidget(target);
  heading->addStretch();
  auto *header = new QFormLayout;
  header->setRowWrapPolicy(QFormLayout::WrapLongRows);
  header->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  layout->addLayout(header);

  auto *form = new QFormLayout;
  form->setRowWrapPolicy(QFormLayout::WrapLongRows);
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  form->setLabelAlignment(Qt::AlignLeading | Qt::AlignVCenter);
  layout->addLayout(form);
  auto *hint = new QLabel(&dialog);
  hint->setObjectName("dataPresentationHint");
  hint->setTextFormat(Qt::PlainText);
  hint->setWordWrap(true);
  hint->setProperty("statusLine", true);
  layout->addWidget(hint);

  // Create the fields in reading order so Tab follows the visible rows.
  auto *width = new QSpinBox(&dialog);
  width->setObjectName("arrayElementSize");
  width->setRange(1, ::neverd::limits::gui::kMaxArrayElementBytes);
  width->setValue(::neverd::limits::gui_config::kDefaultArrayElementBytes);
  auto *count = new QSpinBox(&dialog);
  count->setObjectName("arrayCount");
  count->setRange(1, ::neverd::limits::gui::kMaxArrayElements);
  count->setValue(::neverd::limits::gui_config::kDefaultArrayElements);
  auto *type = new QLineEdit(&dialog);
  type->setObjectName("dataPresentationType");
  type->setClearButtonEnabled(true);
  auto *alignment = new QComboBox(&dialog);
  alignment->setObjectName("dataAlignment");
  for (int value = 2; value <= ::neverd::limits::gui::kMaxDataAlignment;
       value *= 2)
    alignment->addItem(QString::number(value), value);
  alignment->setCurrentIndex(
      alignment->findData(::neverd::limits::gui_config::kDefaultDataAlignment));
  auto *flags = new QCheckBox(tr("Combine bit flags"), &dialog);
  flags->setObjectName("enumFlags");
  type->setVisible(kind != "alignment");
  width->setVisible(kind == "array");
  count->setVisible(kind == "array");
  alignment->setVisible(kind == "alignment");
  flags->setVisible(kind == "enum");
  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  if (kind == "array") {
    form->addRow(tr("Element size in bytes:"), width);
    form->addRow(tr("Element count:"), count);
    form->addRow(tr("Local type (optional):"), type);
    // Wrap the total as a unit, never the address or individual digits.
    auto *summary = new QHBoxLayout;
    summary->addStretch();
    auto *caption = new QLabel(tr("Total bytes"), &dialog);
    caption->setProperty("statusLine", true);
    summary->addWidget(caption);
    auto *total = new QLabel(&dialog);
    total->setObjectName("arrayTotalBytes");
    total->setFont(Theme::instance().codeFont());
    total->setTextInteractionFlags(Qt::TextSelectableByMouse);
    caption->setBuddy(total);
    summary->addWidget(total);
    header->addRow(identity, summary);
    const auto limit = dialog.locale().formattedDataSize(
        ::neverd::sdk::kMaxDataItemArrayBytes, 0);
    const auto guidance =
        tr("The entire range must be initialized and fit within %1. The type "
           "must match the element size.")
            .arg(limit);
    const auto warning =
        tr("The array exceeds %1. Reduce the element size or count.")
            .arg(limit);
    auto *ok = buttons->button(QDialogButtonBox::Ok);
    const auto updateSize = [width, count, total, hint, ok, guidance, warning] {
      // Each spin box fits an int, but their product need not.
      const qint64 bytes = qint64(width->value()) * count->value();
      total->setText(total->locale().toString(bytes));
      const bool tooLarge = bytes > ::neverd::sdk::kMaxDataItemArrayBytes;
      hint->setText(tooLarge ? warning : guidance);
      ok->setEnabled(!tooLarge);
    };
    connect(width, &QSpinBox::valueChanged, &dialog, updateSize);
    connect(count, &QSpinBox::valueChanged, &dialog, updateSize);
    updateSize();
    width->setFocus();
    width->selectAll();
  } else if (kind == "alignment") {
    header->addRow(identity);
    form->addRow(tr("Alignment (bytes):"), alignment);
    hint->setText(tr("The marked range ends on this boundary."));
    alignment->setFocus();
  } else {
    header->addRow(identity);
    form->addRow(tr("Enum name:"), type);
    form->addRow(flags);
    hint->setText(
        tr("Use an enum declared in Local Types. Unknown bits stay numeric."));
    type->setFocus();
  }
  connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  layout->addWidget(buttons);
  dialog.resize(::neverd::limits::gui_config::kMainWindowInputDialogWidth,
                dialog.sizeHint().height());
  if (dialog.exec() != QDialog::Accepted || session_.epoch() != epoch ||
      session_.revision() != revision || currentAddress() != address)
    return;
  QJsonObject request{{"address", hexAddress(*address)}, {"action", kind}};
  if (kind == "array") {
    request.insert("element_size", width->value());
    request.insert("count", count->value());
    request.insert("type", type->text().trimmed());
  }
  if (kind == "alignment")
    request.insert("alignment", alignment->currentData().toInt());
  if (kind == "enum") {
    request.insert("type", type->text().trimmed());
    request.insert("flags", flags->isChecked());
    if (operand)
      request.insert("operand", *operand);
  }
  session_.editDataPresentation(
      kind == "enum" ? "operand_format" : "item_define", request, epoch);
}

void MainWindow::editStackFrame(int mode) {
  // A code window's stack variables are those of the function it shows; an
  // instruction's SP and operand are the disassembly's.
  const QPointer<CodeView> code = mode == 0 ? focusedCodeView() : nullptr;
  const bool fromCode = code;
  const auto function = fromCode ? code->text()->function() : currentFunction();
  const auto address = currentAddress();
  if (!function || session_.readOnly())
    return;
  const auto epoch = session_.epoch();
  const auto revision = session_.revision();
  const QPointer<QWidget> owner = commandWindow();
  session_.read(
      "stack_frame", {{"address", hexAddress(*function)}}, this,
      [this, function, address, epoch, revision, owner, mode, code,
       fromCode](const QJsonObject &reply) {
        const auto now = !fromCode ? currentFunction()
                         : code    ? code->text()->function()
                                   : std::nullopt;
        if (!owner || session_.epoch() != epoch ||
            session_.revision() != revision || now != function)
          return;
        auto policy = reply.value("policy").toObject();
        policy.remove("input_sha256");
        policy.insert("snapshot", reply.value("snapshot"));
        const auto stale = reply.value("stale").toString();
        QDialog dialog(owner);
        dialog.setObjectName("stackFrameDialog");
        dialog.setWindowTitle(mode == 1 ? tr("Change stack pointer")
                                        : tr("Stack variables"));
        dialog.resize(680, 440);
        auto *layout = new QVBoxLayout(&dialog);
        auto *label = new QLabel(
            stale.isEmpty()
                ? tr("Offsets are relative to SP at function entry. "
                     "Corrections apply to source analysis. Reset restores "
                     "automatic analysis. Naming physical stack storage "
                     "pauses LLVM optimizations for that function's C view.")
                : stale +
                      tr(". Reset the obsolete corrections before editing."),
            &dialog);
        label->setWordWrap(true);
        if (stale.isEmpty())
          label->setProperty("statusLine", true);
        layout->addWidget(label);
        QLineEdit *after = nullptr;
        QComboBox *basis = nullptr;
        QTableWidget *table = nullptr;
        QJsonObject instruction;
        if (mode == 1) {
          for (const auto &value : reply.value("instructions").toArray())
            if (address &&
                parseAddress(value.toObject().value("address").toString()) ==
                    address)
              instruction = value.toObject();
          if (!instruction.value("correctable").toBool()) {
            output_->append(tr("Select a retained non-branch instruction in "
                               "the disassembly"),
                            1);
            return;
          }
          layout->addWidget(new QLabel(
              tr("Instruction: %1; SP before: %2; SP after: %3")
                  .arg(instruction.value("address").toString(),
                       instruction.value("before").isDouble()
                           ? QString::number(
                                 instruction.value("before").toInteger())
                           : tr("unknown"),
                       instruction.value("after").isDouble()
                           ? QString::number(
                                 instruction.value("after").toInteger())
                           : tr("unknown")),
              &dialog));
          basis = new QComboBox(&dialog);
          basis->addItem(
              tr("Absolute offset after instruction, relative to entry SP"));
          if (instruction.value("before").isDouble())
            basis->addItem(tr("Net SP change made by this instruction"));
          layout->addWidget(basis);
          after = new QLineEdit(
              instruction.value("after").isDouble()
                  ? QString::number(instruction.value("after").toInteger())
                  : QString(),
              &dialog);
          after->setObjectName("stackPointerAfter");
          layout->addWidget(after);
        } else {
          table = new QTableWidget(0, 4, &dialog);
          table->setObjectName("stackVariablesTable");
          table->setHorizontalHeaderLabels({tr("Entry offset"), tr("Bytes"),
                                            tr("Name"),
                                            tr("C type (optional)")});
          table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
          QMap<QString, QJsonObject> rows;
          for (const auto &value : reply.value("accesses").toArray()) {
            const auto row = value.toObject();
            if (row.value("offset").toInteger() >= 0)
              continue;
            if (mode == 2 &&
                (!address ||
                 parseAddress(row.value("address").toString()) != address))
              continue;
            rows.insert(QString::number(row.value("offset").toInteger()) + ":" +
                            QString::number(row.value("bytes").toInt()),
                        row);
          }
          for (const auto &value : policy.value("variables").toArray()) {
            const auto row = value.toObject();
            rows.insert(QString::number(row.value("offset").toInteger()) + ":" +
                            QString::number(row.value("bytes").toInt()),
                        row);
          }
          if (rows.isEmpty()) {
            output_->append(tr("No exact local stack access is available here. "
                               "Repair unknown SP first."),
                            1);
            return;
          }
          for (const auto &row : rows) {
            const int index = table->rowCount();
            table->insertRow(index);
            const QStringList values{
                QString::number(row.value("offset").toInteger()),
                QString::number(row.value("bytes").toInt()),
                row.value("name").toString(), row.value("type").toString()};
            for (int col = 0; col < 4; ++col)
              table->setItem(index, col, new QTableWidgetItem(values[col]));
          }
          layout->addWidget(table);
        }
        const auto buttons = correctionButtons(dialog);
        buttons.apply->setObjectName("stackFrameApply");
        buttons.reset->setObjectName("stackFrameReset");
        bool reset = false;
        buttons.apply->setEnabled(stale.isEmpty());
        connect(buttons.reset, &QPushButton::clicked, &dialog, [&] {
          reset = true;
          dialog.accept();
        });
        if (!table) {
          // A few lines stand as tall as they need and stay at the top; in
          // the height the table takes they drifted apart.
          layout->addStretch(1);
          layout->addWidget(buttons.box);
          const auto fit = [&dialog, layout] {
            const int needed = layout->totalHeightForWidth(dialog.width());
            if (dialog.height() < needed)
              dialog.resize(dialog.width(), needed);
          };
          dialog.resize(dialog.width(),
                        layout->totalHeightForWidth(dialog.width()));
          // Again once it shows: a platform's frame or font may give the
          // wrapped text less room than was measured before.
          QTimer::singleShot(0, &dialog, fit);
        } else {
          layout->addWidget(buttons.box);
        }
        if (dialog.exec() != QDialog::Accepted || session_.epoch() != epoch ||
            session_.revision() != revision || currentFunction() != function)
          return;
        if (!reset && after) {
          const auto parsed =
              parseSignedDecimalOrHex(after->text().trimmed().toStdString());
          if (!parsed || *parsed < -(1 << 20) || *parsed > (1 << 20)) {
            output_->append(tr("Enter a signed SP offset within one MiB"), 1);
            return;
          }
          qint64 value = *parsed;
          if (basis->currentIndex() == 1)
            value += instruction.value("before").toInteger();
          QJsonArray points;
          for (const auto &p : policy.value("points").toArray())
            if (p.toObject().value("address") != instruction.value("address"))
              points.append(p);
          points.append(QJsonObject{{"address", instruction.value("address")},
                                    {"after", value}});
          policy.insert("points", points);
        }
        if (!reset && table) {
          QJsonArray variables;
          for (int row = 0; row < table->rowCount(); ++row) {
            if (table->item(row, 2)->text().trimmed().isEmpty())
              continue;
            const auto at = parseSignedDecimalOrHex(
                table->item(row, 0)->text().trimmed().toStdString());
            const auto bytes = parseSignedDecimalOrHex(
                table->item(row, 1)->text().trimmed().toStdString());
            if (!at || !bytes) {
              output_->append(tr("Invalid stack slot offset or width"), 1);
              return;
            }
            variables.append(
                QJsonObject{{"offset", qint64(*at)},
                            {"bytes", qint64(*bytes)},
                            {"name", table->item(row, 2)->text().trimmed()},
                            {"type", table->item(row, 3)->text().trimmed()}});
          }
          policy.insert("variables", variables);
        }
        session_.editCode({{"address", hexAddress(*function)},
                           {"kind", "stack_frame"},
                           {"representation", "c"},
                           {"reset", reset},
                           {"stack_frame", policy}},
                          epoch);
      });
}

void MainWindow::editCallType(bool resetAll) {
  const QPointer<CodeView> view = focusedCodeView();
  if (!view || session_.readOnly() || !view->text()->function() ||
      view->text()->loading())
    return;
  const auto epoch = session_.epoch();
  const auto revision = session_.revision();
  const auto function = view->text()->function();
  const auto options = view->text()->sourceOptions();
  const auto addresses = view->text()->currentAddresses();
  QJsonObject request{{"address", hexAddress(*function)},
                      {"representation", view->shownRepresentation()},
                      {"source_options", options},
                      {"kind", "call_type"}};
  session_.read(
      "call_sites", request, this,
      [this, view, epoch, revision, function, options, addresses, request,
       resetAll](const QJsonObject &reply) mutable {
        if (!view || session_.epoch() != epoch ||
            session_.revision() != revision ||
            view->text()->function() != function ||
            view->text()->sourceOptions() != options)
          return;
        request.insert("snapshot", reply.value("snapshot"));
        if (resetAll) {
          request.insert("action", "clear");
          session_.editCode(request, epoch);
          return;
        }
        QList<QJsonObject> calls;
        QStringList labels;
        for (const auto &value : reply.value("calls").toArray()) {
          const auto call = value.toObject();
          const auto address =
              parseAddress(call.value("instruction").toString());
          if (!address || !addresses.contains(*address))
            continue;
          calls.append(call);
          labels.append(call.value("instruction").toString() + "  →  " +
                        call.value("target").toString(tr("indirect call")) +
                        "  (" +
                        QString::number(call.value("sequence").toInt()) + ")");
        }
        if (calls.isEmpty()) {
          output_->append(tr("Put the cursor on a pseudocode row mapped to an "
                             "original call instruction"),
                          1);
          return;
        }
        int index = 0;
        if (calls.size() > 1) {
          bool accepted = false;
          const auto selected = QInputDialog::getItem(
              view->window(), tr("Select call instruction"),
              tr("This source row contains multiple calls:"), labels, 0, false,
              &accepted);
          if (!accepted)
            return;
          index = labels.indexOf(selected);
        }
        const auto call = calls[index];
        const auto id = call.value("id").toString();
        const auto stated =
            reply.value("types").toObject().value(id).toObject();
        QDialog dialog(view->window());
        dialog.setObjectName("callTypeDialog");
        dialog.setWindowTitle(tr("Set call type"));
        dialog.resize(660, 440);
        auto *layout = new QVBoxLayout(&dialog);
        auto *subject =
            new QLabel(tr("Call at %1. This declaration applies to this call "
                          "only in both C views.")
                           .arg(call.value("instruction").toString()),
                       &dialog);
        subject->setWordWrap(true);
        subject->setProperty("statusLine", true);
        layout->addWidget(subject);
        layout->addWidget(new QLabel(
            tr("C declaration (include ... for a variadic call):"), &dialog));
        auto *declaration = new QPlainTextEdit(&dialog);
        declaration->setObjectName("callTypeDeclaration");
        declaration->setPlainText(
            stated.value("declaration").toString("int64_t call(void);"));
        layout->addWidget(declaration);
        // Longer than the dialog is wide: unwrapped, it ended at "default p".
        auto *actualsLabel = new QLabel(
            tr("Actual variadic argument types for this call, one per line "
               "(use int or double after default promotions):"),
            &dialog);
        actualsLabel->setWordWrap(true);
        layout->addWidget(actualsLabel);
        auto *actuals = new QPlainTextEdit(&dialog);
        actuals->setObjectName("callTypeActuals");
        QStringList types;
        for (const auto &type : stated.value("variadic_types").toArray())
          types.append(type.toString());
        actuals->setPlainText(types.join('\n'));
        layout->addWidget(actuals);
        const auto buttons = correctionButtons(dialog);
        buttons.apply->setObjectName("callTypeApply");
        buttons.reset->setObjectName("callTypeReset");
        bool reset = false;
        connect(buttons.reset, &QPushButton::clicked, &dialog, [&] {
          reset = true;
          dialog.accept();
        });
        layout->addWidget(buttons.box);
        if (dialog.exec() != QDialog::Accepted || !view ||
            session_.epoch() != epoch || session_.revision() != revision ||
            view->text()->function() != function ||
            view->text()->sourceOptions() != options)
          return;
        request.insert("call_id", id);
        request.insert("reset", reset);
        request.insert("declaration", declaration->toPlainText().trimmed());
        QJsonArray arguments;
        for (const auto &line : actuals->toPlainText().split('\n'))
          if (!line.trimmed().isEmpty())
            arguments.append(line.trimmed());
        request.insert("variadic_types", arguments);
        session_.editCode(request, epoch);
        // Restore focus after the modal dialog and its activation state retire.
        QTimer::singleShot(0, view, [this, view, epoch, function] {
          if (!view || session_.epoch() != epoch ||
              view->text()->function() != function)
            return;
          view->window()->activateWindow();
          view->text()->setFocus();
        });
      });
}

void MainWindow::editVariable(const QString &action) {
  const QPointer<CodeView> view = focusedCodeView();
  if (!view || session_.readOnly() || !view->text()->function())
    return;
  const auto target = view->text()->renameTarget();
  if (action != "clear" && (!target || !target->contains("variable_id")))
    return;
  const auto epoch = session_.epoch();
  const auto identity = view->text()->function();
  const auto options = view->text()->sourceOptions();
  QJsonObject request{{"address", hexAddress(*identity)},
                      {"representation", view->shownRepresentation()},
                      {"source_options", options},
                      {"kind", "variables"},
                      {"action", action}};
  if (target) {
    request.insert("variable_id", target->value("variable_id"));
    if (action != "clear")
      request.insert("snapshot", target->value("snapshot"));
  }
  session_.read(
      "source_variables", request, this,
      [this, view, epoch, identity, options, request,
       action](const QJsonObject &reply) mutable {
        if (!view || session_.epoch() != epoch ||
            view->text()->function() != identity ||
            view->text()->sourceOptions() != options)
          return;
        if (request.contains("snapshot") &&
            request.value("snapshot") != reply.value("snapshot")) {
          output_->append(
              tr("The source analysis changed; select the variable again"), 1);
          return;
        }
        request.insert("snapshot", reply.value("snapshot"));
        if (action == "map") {
          QStringList labels;
          QList<QString> ids;
          for (const auto &entry : reply.value("variables").toArray()) {
            const auto v = entry.toObject();
            if (v.value("ambiguous").toBool(true) || v.contains("address") ||
                v.value("id") == request.value("variable_id"))
              continue;
            labels.append(v.value("name").toString() + "  (" +
                          v.value("type").toString() + ")  [" +
                          v.value("id").toString() + "]");
            ids.append(v.value("id").toString());
          }
          if (labels.isEmpty()) {
            output_->append(
                tr("No other unambiguous local variable is available"), 1);
            return;
          }
          bool accepted = false;
          const auto selected = QInputDialog::getItem(
              view->window(), tr("Map variable"),
              tr("Destination variable (the engine checks copy relationships "
                 "and live ranges):"),
              labels, 0, false, &accepted);
          if (!accepted)
            return;
          request.insert("to", ids.at(labels.indexOf(selected)));
        } else if (action == "unmap" || action == "unsplit") {
          const auto edits = reply.value("associations").toArray();
          const auto results = reply.value("results").toArray();
          const auto kind = action == "unmap" ? "map" : "split";
          int found = -1;
          for (int i = 0; i < edits.size() && i < results.size(); ++i)
            if (edits[i].toObject().value("kind") == kind &&
                results[i].toObject().value("outputs").toArray().contains(
                    request.value("variable_id")))
              found = i;
          if (found < 0) {
            output_->append(
                tr("This variable has no matching association. Use Reset "
                   "variable associations to remove stale edits."),
                1);
            return;
          }
          request.insert("association", found);
        }
        if (session_.epoch() != epoch || !view ||
            view->text()->function() != identity ||
            view->text()->sourceOptions() != options)
          return;
        session_.editCode(request, epoch);
        view->text()->setFocus();
      });
}

void MainWindow::convertToStruct() {
  CodeView *code = focusedCodeView();
  if (!code || session_.readOnly() || !session_.convertsParameters())
    return;
  const QPointer<CodeView> view = code;
  const auto function = code->text()->function();
  const auto target = code->text()->renameTarget();
  if (!function || !target || !target->contains(QStringLiteral("parameter"))) {
    output_->append(
        tr("Put the cursor on a parameter of the function to convert it"), 1);
    return;
  }
  const int parameter = target->value(QStringLiteral("parameter")).toInt();
  const QString name = target->value(QStringLiteral("name")).toString();
  const auto epoch = session_.epoch();
  TypePickerDialog dialog(
      session_, {{"function", hexAddress(*function)}, {"parameter", parameter}},
      name, view->window());
  const bool accepted = dialog.exec() == QDialog::Accepted;
  if (view) {
    view->window()->activateWindow();
    view->text()->setFocus();
  }
  if (!accepted || session_.epoch() != epoch)
    return;
  // The type names the parameter too when the user gave it another name.
  QString type = dialog.typeName() + QStringLiteral(" *");
  if (dialog.parameterName() != name)
    type += dialog.parameterName();
  session_.read(
      QStringLiteral("function_type"),
      {{"address", hexAddress(*function)},
       {"parameter", parameter},
       {"type", type}},
      this,
      [this, function = *function, epoch](const QJsonObject &reply) {
        if (session_.epoch() == epoch)
          session_.editFunction(
              function, {{"type", reply.value(QStringLiteral("declaration"))}},
              epoch);
      },
      [this](const QString &, const QString &message) {
        output_->append(tr("Cannot convert the parameter: %1")
                            .arg(workerDiagnostic(message)),
                        2);
      });
}

void MainWindow::formatCodeNumber(CodeView *code,
                                  std::optional<LiteralRadix> radix) {
  if (session_.readOnly())
    return;
  const auto function = code->text()->function();
  const auto target = code->text()->numberTarget();
  if (!function || !target) {
    output_->append(tr("Put the cursor on a number of the pseudocode to "
                       "change its base"),
                    1);
    return;
  }
  const auto base =
      radix.value_or(target->shown == LiteralRadix::Hex ? LiteralRadix::Decimal
                                                        : LiteralRadix::Hex);
  // A base whose spelling would change the literal's C type, or a character
  // constant of something else than ASCII characters, says so instead.
  if (base != LiteralRadix::Number &&
      !spellIntegerLiteral(target->literal, base, target->syntax)) {
    output_->append(tr("%1 has no spelling in that base with the same type")
                        .arg(QString::fromStdString(target->literal.Text)),
                    1);
    return;
  }
  const auto name = literalRadixName(base);
  session_.editCode(
      {{"address", hexAddress(*function)},
       {"representation", code->shownRepresentation()},
       {"source_options", code->text()->sourceOptions()},
       {"kind", "number"},
       {"line", target->line},
       {"anchor", target->anchor},
       {"index", target->index},
       {"radix", QString::fromLatin1(name.data(), qsizetype(name.size()))}},
      session_.epoch());
}

void MainWindow::addNumberActions(QMenu &parent, CodeView *code) {
  const auto target = code->text()->numberTarget();
  if (!target || session_.readOnly())
    return;
  // Each base shows what the number would read in it, the decompiler's own
  // choice first; the one the user gave it is checked.
  auto *menu = parent.addMenu(icon(QStringLiteral("operand_number")),
                              tr("Number format"));
  menu->setObjectName(QStringLiteral("codeNumberFormat"));
  auto *group = new QActionGroup(menu);
  const QPointer<CodeView> view = code;
  const auto add = [&](LiteralRadix radix, const QIcon &image,
                       const QString &title) {
    const auto spelled =
        radix == LiteralRadix::Number
            ? std::optional(target->literal.Text)
            : spellIntegerLiteral(target->literal, radix, target->syntax);
    auto *action =
        menu->addAction(image, spelled ? title + QLatin1Char('\t') +
                                             QString::fromStdString(*spelled)
                                       : title);
    action->setObjectName(QStringLiteral("codeNumber_") +
                          QString::fromLatin1(literalRadixName(radix).data()));
    action->setCheckable(true);
    action->setChecked(target->chosen == radix);
    action->setEnabled(spelled.has_value());
    group->addAction(action);
    connect(action, &QAction::triggered, this, [this, view, radix] {
      if (view)
        formatCodeNumber(view, radix);
    });
  };
  const auto like = [this](ActionId id) {
    auto *action = actions_.action(id);
    return std::pair{action->icon(), action->text()};
  };
  for (const auto &[radix, id] :
       {std::pair{LiteralRadix::Number, ActionId::EditOperandNumber},
        std::pair{LiteralRadix::Hex, ActionId::EditOperandHex},
        std::pair{LiteralRadix::Decimal, ActionId::EditOperandDecimal}}) {
    const auto [image, title] = like(id);
    add(radix, image, title);
  }
  add(LiteralRadix::Octal, icon(QStringLiteral("operand_octal")), tr("Octa&l"));
  for (const auto &[radix, id] :
       {std::pair{LiteralRadix::Binary, ActionId::EditOperandBinary},
        std::pair{LiteralRadix::Char, ActionId::EditOperandChar}}) {
    const auto [image, title] = like(id);
    add(radix, image, title);
  }
  parent.addSeparator();
}

void MainWindow::editFunction(Address entry) {
  // The dialog shows what the worker reports now, and its edits go to the
  // session they were made for.
  const auto epoch = session_.epoch();
  const QPointer<QWidget> owner = commandWindow();
  session_.read(
      QStringLiteral("function_attributes"), {{"address", hexAddress(entry)}},
      this, [this, entry, epoch, owner](const QJsonObject &attributes) {
        if (!owner || session_.epoch() != epoch)
          return;
        const int digits = session_.bitness() == 64 ? 16 : 8;
        const auto shown = [&](const QJsonValue &value) {
          const auto address = addressValue(value);
          if (!address)
            return QString();
          const auto *region = space_.regionOf(*address);
          return (region ? region->name + QLatin1Char(':') : QString()) +
                 displayAddress(*address, digits);
        };
        FunctionEditDialog dialog(attributes, shown(attributes.value("start")),
                                  shown(attributes.value("end")), owner);
        if (dialog.exec() != QDialog::Accepted || session_.epoch() != epoch)
          return;
        // A new name is a rename, and the attributes an edit of their own:
        // each is a step of the history.  The edit follows the rename, so a
        // name the worker refuses applies neither.
        const auto edit = [this, entry, epoch,
                           changed = dialog.changedAttributes()] {
          session_.editFunction(entry, changed, epoch);
        };
        if (const auto name = dialog.name();
            !name.isEmpty() && name != attributes.value("name").toString())
          session_.rename(entry, name, epoch, edit);
        else
          edit();
      });
}

//===----------------------------------------------------------------------===//
// Desktop
//===----------------------------------------------------------------------===//

void MainWindow::toggleFocusMode() {
  if (!focusLayout_.isEmpty()) {
    leaveFocusMode();
    return;
  }
  auto *action = actions_.action(ActionId::ViewFocusMode);
  if (!session_.loaded()) {
    action->setChecked(false);
    return;
  }
  auto *assembly = dockForView(disassembly_);
  if (!assembly) {
    action->setChecked(false);
    return;
  }
  // Include the on-demand code pane in the snapshot, even when it is closed.
  auto *code = codeView(CodeView::pseudocodeRepresentation());
  auto *codeDock = docks_.value(PseudocodeDock);
  focusLayout_ = KDDockWidgets::LayoutSaver().serializeLayout();
  focusReturn_ = QApplication::focusWidget();
  if (!focusReturn_)
    focusReturn_ = disassembly_;
  action->setChecked(true);

  assembly->open();
  assembly->setFloating(true);
  auto *floating = assembly->QWidget::window();
  if (!floating->isMaximized())
    floating->resize(
        size().boundedTo(floating->screen()->availableGeometry().size()));
  assembly->dockWidget()->addDockWidgetToContainingWindow(
      codeDock->dockWidget(), KDDockWidgets::Location_OnRight,
      assembly->dockWidget());
  auto *output = docks_.value(OutputDock);
  const int outputHeight = std::clamp(int(floating->height() * OutputShare),
                                      MinimumOutputHeight, MaximumOutputHeight);
  assembly->dockWidget()->addDockWidgetToContainingWindow(
      output->dockWidget(), KDDockWidgets::Location_OnBottom, nullptr,
      InitialOption(QSize(0, outputHeight)));
  const int difference = assembly->dockWidget()->sizeInLayout().width() -
                         codeDock->dockWidget()->sizeInLayout().width();
  codeDock->dockWidget()->resizeInLayout(difference / 2, 0, 0, 0);
  assembly->setAsCurrentTab();
  codeDock->setAsCurrentTab();
  output->setAsCurrentTab();
  showPseudocode(code->representation(), CodeOpen::FocusPreview);
  floating->showMaximized();
  focusToolbar_ = actions_.buildFocusToolbar(floating);
  addHistoryLists(*focusToolbar_);
  if (!addFloatingWindowToolbar(*floating, *focusToolbar_))
    delete focusToolbar_.data();
  floating->raise();
  floating->activateWindow();
  disassembly_->focusContent();
  auto *workspace =
      qobject_cast<KDDockWidgets::QtWidgets::FloatingWindow *>(floating);
  auto *area = KDDockWidgets::QtCommon::View_qt::asQWidget(
      workspace->floatingWindow()->dropArea()->view());
  auto *functions = new ChooserView(session_, space_, ChooserKind::Functions);
  focusFunctions_ = functions;
  functions->table()->setObjectName(QStringLiteral("focusFunctionsList"));
  functions->setFilterText({});
  connectFunctions(functions);
  functions->model().reload();
  if (const auto function = disassembly_->currentFunction())
    functions->revealAddress(*function);
  focusSidebar_ =
      new FocusSidebar(*floating, *area, *functions, tr("Functions"));
  // Plugin views, such as the Ask Agent button and its conversation,
  // stay with the person in the workspace that covers the workbench.
  pluginUi_->lendViews(*floating, [this,
                                   workspace = QPointer<QWidget>(floating),
                                   content = QPointer<QWidget>(area)] {
    return workspace && content ? pluginViewArea(*workspace, content) : QRect();
  });
  updateActions();
}

QRect MainWindow::pluginViewArea(const QWidget &surface,
                                 const QWidget *content) const {
  QRect area = content && surface.isAncestorOf(content)
                   ? QRect(content->mapTo(&surface, QPoint{}), content->size())
                   : surface.contentsRect();
  // Floating plugin views keep off the command line when it runs along the
  // foot of the window, under either bottom corner.
  if (const auto *line = output_ ? output_->commandLine() : nullptr;
      line && line->isVisible() && surface.isAncestorOf(line)) {
    const QRect row(line->mapTo(&surface, QPoint{}), line->size());
    if (row.bottom() >= area.bottom() - row.height() / 2 &&
        output_->width() >= area.width() / 2) {
      area.setBottom(std::min(area.bottom(), row.top() - 1));
      // The launcher must not cover the log's vertical scroll bar. Reserve
      // its side even before the log fills, so the launcher doesn't jump.
      const int extent = output_->style()->pixelMetric(
          QStyle::PM_ScrollBarExtent, nullptr, output_);
      if (output_->isRightToLeft())
        area.adjust(extent, 0, 0, 0);
      else
        area.adjust(0, 0, -extent, 0);
    }
  }
  return area;
}

void MainWindow::resetFocusSequence() {
  focusSequenceTimer_.stop();
  focusSequenceCount_ = 0;
  focusSequenceView_.clear();
}

void MainWindow::leaveFocusMode() {
  resetFocusSequence();
  if (focusLayout_.isEmpty())
    return;
  const auto layout = std::exchange(focusLayout_, {});
  const auto focus = std::exchange(focusReturn_, {});
  // The workspace goes away with the layout before focus mode.
  if (pluginUi_)
    pluginUi_->returnViews();
  focusFunctions_.clear();
  delete focusSidebar_.data();
  if (auto *toolbar = focusToolbar_.data()) {
    focusToolbar_.clear();
    toolbar->hide();
    // A toolbar command can exit focus mode while its button is dispatching.
    // Keep it alive until that event returns, even if the floating pane closes.
    toolbar->setParent(this);
    toolbar->deleteLater();
  }
  actions_.action(ActionId::ViewFocusMode)->setChecked(false);
  if (!restorePanes(*this, layout))
    output_->append(tr("Could not restore the layout before focus mode."), 1);
  if (focus && focus->isVisible()) {
    focus->window()->raise();
    focus->window()->activateWindow();
    focus->setFocus();
  }
}

MainWindow::Dock *MainWindow::dockForView(QWidget *view) const {
  for (auto *dock : docks_)
    if (dock->widget() == view)
      return dock;
  return nullptr;
}

MainWindow::Workspace MainWindow::currentWorkspace() const {
  // Focus mode is temporary, including when saving from its floating toolbar.
  if (!focusLayout_.isEmpty())
    return {focusLayout_, workspaceKey_, focusReturn_};
  return {KDDockWidgets::LayoutSaver().serializeLayout(), workspaceKey_,
          commandFocusWidget()};
}

void MainWindow::resetWorkspaceHistory() {
  previousWorkspace_ = {};
  workspaceKey_.clear();
  actions_.action(ActionId::WindowsLayoutPrevious)->setEnabled(false);
}

void MainWindow::closeDesktopPanes() {
  restoreReviewSpace();
  restoredDocks_.clear();
  defaultSizesPending_ = false;
  // Keep the views (and their documents) alive. A pane made after the target
  // snapshot would otherwise be left in a floating window on restore.
  for (auto *dock : std::as_const(docks_))
    dock->forceClose();
}

void MainWindow::applyWorkspacePreset(ActionId command) {
  leaveFocusMode();
  auto *listing = disassembly_;
  auto *assembly = dockForView(listing);
  if (!assembly)
    return;
  auto *partner = tabCodeView_ && tabCodeView_->text()->function()
                      ? dockForView(tabCodeView_)
                      : docks_.value(HexDock);
  previousWorkspace_ = currentWorkspace();
  closeDesktopPanes();
  addDockWidget(assembly, KDDockWidgets::Location_OnTop);
  if (command == ActionId::WindowsLayoutCompare) {
    addDockWidget(partner, KDDockWidgets::Location_OnRight, assembly,
                  InitialOption(QSize(width() / 2, 0)));
  } else if (command == ActionId::WindowsLayoutReading) {
    addDockWidget(docks_.value(FunctionsDock), KDDockWidgets::Location_OnLeft);
    applyDefaultSizes();
  } else {
    assembly->addDockWidgetAsTab(
        dockNamed(QString::fromLatin1(TypeLibrariesDock)));
    auto *types = dockNamed(QString::fromLatin1(LocalTypesDock));
    assembly->addDockWidgetAsTab(types);
    types->setAsCurrentTab();
  }
  // Closing an extra listing transfers the active view to View-A.
  disassembly_ = listing;
  overview_->setGraph(listing->graph());
  if (command == ActionId::WindowsLayoutTypes)
    localTypes_->focusFilter();
  else
    listing->focusContent();
  workspaceKey_ = actions_.action(command)->objectName();
  updateActions();
}

void MainWindow::restoreWorkspace(Workspace target) {
  leaveFocusMode();
  const auto current = currentWorkspace();
  closeDesktopPanes();
  if (restorePanes(*this, target.panes)) {
    previousWorkspace_ = current;
    workspaceKey_ = target.key;
  } else {
    closeDesktopPanes();
    restorePanes(*this, current.panes);
    target = current;
    QMessageBox::warning(
        this, actions_.menu(QStringLiteral("WorkspaceLayouts"))->title(),
        tr("Could not restore the layout."));
  }
  closeTransientDocks(false);
  if (target.focus && target.focus->isVisible()) {
    target.focus->window()->raise();
    target.focus->window()->activateWindow();
    target.focus->setFocus();
  } else if (disassembly_->isVisible()) {
    disassembly_->focusContent();
  }
  updateActions();
}

void MainWindow::saveDesktop() {
  restoreReviewSpace();
  KDDockWidgets::LayoutSaver().saveToFile(layoutPath());
  fitReviewSpace();
  output_->append(tr("Desktop saved"), 0);
}

void MainWindow::restoreDesktop() {
  restoreReviewSpace();
  leaveFocusMode();
  resetWorkspaceHistory();
  // A document not mentioned in the saved desktop would otherwise float
  // away from the listing when the layout saver removes its temporary slot.
  auto *source = hasBytecode() ? docks_.value(PseudocodeDock) : nullptr;
  const bool reopen = source && source->isOpen();
  if (reopen)
    source->forceClose();
  if (!loadDesktop(*this, layoutPath(), DesktopFrame::Restore)) {
    if (reopen)
      openCodeDock(source);
    output_->append(tr("No saved desktop"), 1);
  } else {
    rememberDesktopPositions();
    if (hasBytecode()) {
      nativeDesktop_.clear();
      showBytecodePanes();
    }
  }
  closeTransientDocks(false);
}

void MainWindow::resetDesktop() {
  leaveFocusMode();
  resetWorkspaceHistory();
  closeDesktopPanes();
  // Closing a pane normally keeps its slot for the next open. A reset
  // discards even the slots of panes that were already closed, so they
  // follow the same tab and split rules as a fresh desktop.
  mainWindow()->layout()->clearLayout();
  applyDefaultLayout();
  if (hasBytecode()) {
    nativeDesktop_.clear();
    showBytecodePanes();
  }
  activateWindow();
  primaryDisassembly_->focusContent();
}

void MainWindow::closeTransientDocks(bool discardContents) {
  if (discardContents || plugins_->jobs().jobs().isEmpty())
    docks_.value(QStringLiteral("analysisPlugins"))->forceClose();
  if (discardContents) {
    leaveFocusMode();
    resetWorkspaceHistory();
  }
  for (auto *dock : std::as_const(codeDocks_)) {
    auto *text = static_cast<CodeView *>(dock->widget())->text();
    if (hasBytecode() && text == bytecode_->code()->text())
      continue;
    if (discardContents || !text->function()) {
      dock->forceClose();
      text->clear();
    }
  }
  for (const auto kind :
       {ChooserKind::SearchResults, ChooserKind::CrossReferences})
    if (auto *view = choosers_.value(int(kind))) {
      auto &model = view->model();
      if (discardContents || (!model.rowCount() && !model.loading())) {
        docks_.value(chooserDockId(kind))->forceClose();
        if (discardContents) {
          model.setRequest({});
          if (kind == ChooserKind::SearchResults)
            model.setLocalRows({});
        }
      }
    }
  if (discardContents || !disassembly_->graphMode())
    docks_.value(OverviewDock)->forceClose();
}

void MainWindow::cycleWindows(bool forward) {
  QList<Dock *> open;
  for (auto *dock : std::as_const(docks_))
    if (dock->isOpen() && dock->widget() && dock->widget()->isVisible())
      open.append(dock);
  if (open.isEmpty())
    return;
  int current = -1;
  for (int i = 0; i < open.size(); ++i)
    if (open[i]->isAncestorOf(QApplication::focusWidget()))
      current = i;
  const int next = (current + (forward ? 1 : -1) + open.size()) % open.size();
  open[next]->raise();
  open[next]->widget()->setFocus(Qt::TabFocusReason);
}

void MainWindow::scheduleQuickStart() {
  if (startupQuickStartPending_)
    return;
  startupQuickStartPending_ = true;
  QTimer::singleShot(0, this, [this] {
    if (!std::exchange(startupQuickStartPending_, false) || session_.loaded() ||
        session_.opening() || quickStart_ || quitting_)
      return;
    showQuickStart();
  });
}

void MainWindow::showQuickStart() {
  startupQuickStartPending_ = false;
  if (quickStart_) {
    quickStart_->setWindowState(quickStart_->windowState() &
                                ~Qt::WindowMinimized);
    quickStart_->raise();
    quickStart_->activateWindow();
    return;
  }
  // Before the workbench shows, the quick start greets alone, as IDA's
  // does: a window of its own until the user chooses how to start, when the
  // workbench takes its place.  Closing it then quits.
  const bool greeting = !isVisible();
  auto *dialog = new QuickStartDialog(
      [this](QWidget *parent) { return askForFile(parent); },
      greeting ? nullptr : this);
  // Qt would quit when the greeting closes as the last window, even once
  // the user chose how to start; closing it quits below instead.
  dialog->setAttribute(Qt::WA_QuitOnClose, false);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  quickStart_ = dialog;
  connect(dialog, &QDialog::finished, this, [this, dialog, greeting] {
    quickStart_ = nullptr;
    const auto start = dialog->start();
    const auto file = dialog->file();
    if (start == QuickStartDialog::Start::None) {
      if (greeting)
        // Closing can originate inside Cocoa's termination callback.
        QMetaObject::invokeMethod(qApp, &QCoreApplication::quit,
                                  Qt::QueuedConnection);
      return;
    }
    // A chosen file shows the workbench as it starts to load, after the
    // questions asked before the load greet alone too.
    if (greeting)
      maximizeWorkbenchOnShow_ = true;
    if (start == QuickStartDialog::Start::New)
      chooseLoader(file);
    else if (start == QuickStartDialog::Start::Previous)
      openFile(file);
    else
      showWorkbench();
  });
  // Quick Start is a restorable application window. An application-modal
  // Cocoa session keeps blocking Dock reopen and Quit after minimization.
  dialog->show();
}

void MainWindow::showWorkbench() {
  asksBeforeShowing_ = false;
  if (isVisible())
    return;
  initializeLayout();
  gnome::boundMaximumSize(*this);
  show();
  // Frameless Windows maximization must follow the first native Show so Qt
  // retains a valid normal rectangle for the restore button and edge drags.
  if (std::exchange(maximizeWorkbenchOnShow_, false)) {
    if (frame_)
      frame_->setWindowState(Qt::WindowMaximized);
    else
      showMaximized();
  }
  gnome::widenResizeEdges(*this);
}

QByteArray MainWindow::saveWindowedGeometry() const {
  return frame_ ? frame_->saveWindowedGeometry() : saveGeometry();
}

bool MainWindow::restoreWindowedGeometry(const QByteArray &geometry) {
  return frame_ ? frame_->restoreWindowedGeometry(geometry)
                : restoreGeometry(geometry);
}

QHash<QString, QByteArray> MainWindow::projectState() const {
  QHash<QString, QByteArray> state;
  QJsonObject location;
  if (const auto address = currentAddress())
    location.insert(QStringLiteral("address"), hexAddress(*address));
  if (const auto function = currentFunction())
    location.insert(QStringLiteral("function"), hexAddress(*function));
  location.insert(QStringLiteral("graph"), disassembly_->graphMode());
  state.insert(QString::fromLatin1(ProjectDatabase::LocationState),
               QJsonDocument(location).toJson(QJsonDocument::Compact));
  state.insert(QString::fromLatin1(ProjectDatabase::BookmarksState),
               QJsonDocument(bookmarks_).toJson(QJsonDocument::Compact));
  state.insert(QString::fromLatin1(ProjectDatabase::DesktopState),
               currentWorkspace().panes);
  state.insert(
      QString::fromLatin1(ProjectDatabase::PathfinderState),
      QJsonDocument(pathfinder_ ? pathfinder_->state() : pathfinderState_)
          .toJson(QJsonDocument::Compact));
  return state;
}

void MainWindow::restoreProjectState() {
  const auto &state = session_.databaseState();
  const auto location =
      QJsonDocument::fromJson(
          state.value(QString::fromLatin1(ProjectDatabase::LocationState)))
          .object();
  // The project's bookmarks, else those this machine's settings kept for it.
  QJsonArray rows =
      QJsonDocument::fromJson(
          state.value(QString::fromLatin1(ProjectDatabase::BookmarksState)))
          .array();
  if (rows.isEmpty())
    for (const auto &row : QSettings().value(bookmarksKey()).toList())
      rows.append(QJsonObject::fromVariantMap(row.toMap()));
  showBookmarks(rows);
  // The project's call path, for the Pathfinder its desktop shows or one
  // opened later.
  pathfinderState_ =
      QJsonDocument::fromJson(
          state.value(QString::fromLatin1(ProjectDatabase::PathfinderState)))
          .object();
  if (pathfinder_)
    pathfinder_->restoreState(pathfinderState_);
  if (const auto desktop =
          state.value(QString::fromLatin1(ProjectDatabase::DesktopState));
      !desktop.isEmpty()) {
    if (restorePanes(*this, desktop))
      rememberDesktopPositions();
    else
      output_->append(
          tr("The saved desktop of this database could not be restored."), 1);
  }
  const auto address = addressValue(location.value(QStringLiteral("address")));
  initialAddress_ = address.value_or(session_.entryAddress());
  restoreGraph_ = location.value(QStringLiteral("graph")).toBool();
  navigateInitialAddress();
}

void MainWindow::navigateInitialAddress() {
  if (!initialAddress_ || !session_.loaded() || space_.empty())
    return;
  Address address = *initialAddress_;
  initialAddress_.reset();
  if (!space_.regionOf(address)) {
    address = space_.first();
    for (const auto &region : space_.regions())
      if (region.exec) {
        address = region.start;
        break;
      }
  }
  // This is a browsing position, never a reconstructed program entry point.
  disassembly_->navigate(address, false);
  if (restoreGraph_) {
    const auto epoch = session_.epoch();
    QTimer::singleShot(0, this, [this, epoch] {
      if (session_.loaded() && session_.epoch() == epoch &&
          !disassembly_->graphMode())
        toggleGraph();
    });
  }
  restoreGraph_ = false;
}

void MainWindow::showBookmarks(const QJsonArray &rows) {
  bookmarks_ = rows;
  if (auto *chooser = choosers_.value(int(ChooserKind::Bookmarks)))
    chooser->model().setLocalRows(rows);
}

void MainWindow::setBookmarks(const QJsonArray &rows) {
  showBookmarks(rows);
  // A read-only project is another workbench's to write; its bookmarks stay
  // in this machine's settings.
  if (session_.readOnly()) {
    QVariantList list;
    for (const auto &row : rows)
      list.append(row.toObject().toVariantMap());
    QSettings().setValue(bookmarksKey(), list);
    return;
  }
  session_.saveBookmarks(rows);
}

void MainWindow::packDatabase() {
  if (!session_.loaded())
    return;
  const auto path = QFileDialog::getSaveFileName(
      commandWindow(), tr("Pack database"), session_.databasePath(),
      tr("NeverD databases (*%1)")
          .arg(QLatin1String(ProjectDatabase::Extension)));
  if (path.isEmpty())
    return;
  session_.packDatabase(path.endsWith(QLatin1String(ProjectDatabase::Extension),
                                      Qt::CaseInsensitive)
                            ? path
                            : path + QLatin1String(ProjectDatabase::Extension));
}

QString MainWindow::bookmarksKey() const {
  return QStringLiteral("bookmarks/") +
         QString::fromLatin1(
             QCryptographicHash::hash(session_.projectPath().toUtf8(),
                                      QCryptographicHash::Sha1)
                 .toHex());
}

void MainWindow::showConnections() {
  auto *dialog = new ConnectionsDialog(session_, mcp_, broker_, commandView());
  showModelessDialog(dialog, dialog->parentWidget());
}

void MainWindow::changeEvent(QEvent *event) {
  if (event->type() == QEvent::LanguageChange)
    retranslateUi();
  KDDockWidgets::QtWidgets::MainWindow::changeEvent(event);
}

void MainWindow::retranslateUi() {
  actions_.retranslate();
  if (hasBytecode())
    actions_.setDocumentNavigation(true);
  if (bytecode_)
    bytecode_->retranslate();
  for (auto it = docks_.cbegin(); it != docks_.cend(); ++it) {
    if (const char *title = dockTitles_.value(it.key()))
      it.value()->setTitle(tr(title));
    else if (auto *chooser = qobject_cast<ChooserView *>(it.value()->widget()))
      it.value()->setTitle(chooser->model().title());
  }
  retitleCodeDocks();
  if (hasBytecode())
    docks_.value(DisassemblyDock)->setTitle(bytecode_->listingTitle());
  disassembly_->setSyncName(tr("Hex View-1"));
  // The Toolbars menu names the band by its title.
  navigationToolbar_->setWindowTitle(tr("Navigation band"));
  updateTitle();
  analysisIndicator_->setIdleToolTip(
      tr("Background analysis: references and labels are indexed while you "
         "browse"));
  progress_->retranslate();
  // The free space is worded again now, not at the next periodic refresh.
  diskStatusAge_.invalidate();
  updateStatusBar();
}

void MainWindow::closeEvent(QCloseEvent *event) {
  // The session's queued quitApproved resumes this same close. A second
  // discard prompt then would let the user cancel after the project has
  // already committed to quitting.
  if (!quitting_ && (!canCloseReviews() || !session_.requestQuit())) {
    event->ignore();
    return;
  }
  leaveFocusMode();
  restoreReviewSpace();
  closeBytecode();
  // The project remembers where the user was, like the desktop does.
  if (session_.loaded())
    session_.saveDatabaseState();
  KDDockWidgets::LayoutSaver().saveToFile(layoutPath());
  event->accept();
  KDDockWidgets::QtWidgets::MainWindow::closeEvent(event);
  if (!event->isAccepted())
    return;
  if (!pendingUpdatePackage_.isEmpty())
    finishAvailableUpdate();

  // Floating panes with minimize controls are independent top-level windows.
  // Save their layout first, then close every pane and its auxiliary windows
  // while the session and borrowed view state still exist.
  QSet<QWidget *> owners{this};
  QList<QPointer<Dock>> panes;
  for (auto *dock : std::as_const(docks_)) {
    owners.insert(dock->QWidget::window());
    panes.append(dock);
  }
  QList<QPointer<QWidget>> windows;
  for (auto *window : QApplication::topLevelWidgets()) {
    if (window == this)
      continue;
    for (auto *owner = window; owner; owner = owner->parentWidget())
      if (owners.contains(owner)) {
        windows.append(window);
        break;
      }
  }
  for (const auto &dock : panes)
    if (dock)
      dock->dockWidget()->forceClose();
  for (const auto &window : windows)
    if (window)
      window->close();
  emit shutdownAccepted();
}

} // namespace neverd::gui
