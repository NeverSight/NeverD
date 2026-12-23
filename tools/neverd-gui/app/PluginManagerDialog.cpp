//===- PluginManagerDialog.cpp - Installed plugin management --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Installation controls consume the existing Session adapter and NPH owners.
//===----------------------------------------------------------------------===//

#include "PluginManagerDialog.h"

#include "../ResourceLimits.h"
#include "BidiText.h"
#include "DialogReturnKey.h"
#include "EmptyState.h"
#include "FlowLayout.h"
#include "Icons.h"
#include "PluginServices.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QAbstractItemView>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyle>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace neverd::gui {
namespace {
// Keep the list above the transcript at the normal dialog size. Once the
// panes alone have a full manager width, put the selection beside its details.
// Rotate the existing splitter rather than recreating the selectable document.
class PluginPanes final : public QSplitter {
public:
  using QSplitter::QSplitter;

protected:
  void resizeEvent(QResizeEvent *Event) override {
    const auto Direction =
        Event->size().width() >= ::neverd::limits::gui::plugin::kManagerWidth
            ? Qt::Horizontal
            : Qt::Vertical;
    if (Direction != orientation())
      setOrientation(Direction);
    QSplitter::resizeEvent(Event);
  }
};

QString activationText(PluginJobs &Jobs, const QString &Id) {
  using neverd::plugin::OwnerPhase;
  if (Jobs.retiring(Id))
    return PluginManagerDialog::tr("Stopping");
  if (const auto Owner = Jobs.componentOwner(Id))
    if (const auto State = Jobs.host().snapshot(*Owner)) {
      switch (State->Phase) {
      case OwnerPhase::Activating:
        return PluginManagerDialog::tr("Activating");
      case OwnerPhase::Active:
        return PluginManagerDialog::tr("Active");
      case OwnerPhase::Retiring:
        return PluginManagerDialog::tr("Stopping");
      case OwnerPhase::Closed:
        return PluginManagerDialog::tr("Inactive");
      }
    }
  return PluginManagerDialog::tr("Inactive");
}

// Recolor just the secondary runs. A theme change should not clear a
// selection or scroll a long manifest back to the top.
void styleMetadata(QPlainTextEdit &Details,
                   QList<QTextEdit::ExtraSelection> Spans) {
  const auto Ink = Theme::instance().chrome("SecondaryText");
  for (auto &Span : Spans)
    Span.format.setForeground(Ink);
  Details.setExtraSelections(Spans);
}
} // namespace

PluginManagerDialog::PluginManagerDialog(PluginServices &Services,
                                         QWidget *Parent)
    : WrappingDialog(Parent), Services(Services) {
  setObjectName(QStringLiteral("pluginManagerDialog"));
  setWindowTitle(tr("Plugin manager"));
  setWindowIcon(icon(QStringLiteral("extensions")));
  resize(::neverd::limits::gui::plugin::kManagerWidth,
         ::neverd::limits::gui::plugin::kManagerHeight);
  auto *Layout = new QVBoxLayout(this);
  auto *Commands = new QWidget(this);
  auto *Buttons = new FlowLayout(Commands);
  auto *Import = new QPushButton(tr("Import plugin…"), Commands);
  Import->setObjectName(QStringLiteral("pluginManagerImport"));
  Toggle = new QPushButton(icon(QStringLiteral("undefine")), tr("Disable"),
                           Commands);
  Toggle->setObjectName(QStringLiteral("pluginManagerToggle"));
  Retry = new QPushButton(icon(QStringLiteral("refresh")),
                          tr("Retry activation"), Commands);
  Retry->setObjectName(QStringLiteral("pluginManagerRetry"));
  Uninstall = new QPushButton(icon(QStringLiteral("list_remove")),
                              tr("Uninstall"), Commands);
  Uninstall->setObjectName(QStringLiteral("pluginManagerUninstall"));
  Uninstall->setToolTip(tr("Remove the saved registration. Plugin files and "
                           "task artifacts are kept."));
  Location = new QPushButton(icon(QStringLiteral("open")), tr("Open folder"),
                             Commands);
  Location->setObjectName(QStringLiteral("pluginManagerLocation"));
  Buttons->addWidget(Import);
  for (auto *Button : {Toggle, Retry, Uninstall, Location}) {
    Button->setFlat(true);
    Buttons->addWidget(Button);
  }
  Layout->addWidget(Commands);

  Filter = makeFilterEdit(this);
  Filter->setObjectName(QStringLiteral("pluginManagerFilter"));
  Filter->setPlaceholderText(tr("Filter by plugin name, ID or path"));
  Filter->setAccessibleName(tr("Filter plugins"));
  Layout->addWidget(Filter);
  auto *Splitter = new PluginPanes(Qt::Vertical, this);
  Splitter->setChildrenCollapsible(false);
  Splitter->setHandleWidth(::neverd::limits::gui::kPaneGutter);
  Plugins = new QTreeWidget(Splitter);
  Plugins->setObjectName(QStringLiteral("pluginManagerList"));
  Plugins->setAccessibleName(tr("Installed plugins"));
  Plugins->setHeaderLabels(
      {tr("Plugin"), tr("Version"), tr("Enabled"), tr("Activation")});
  Plugins->setRootIsDecorated(false);
  Plugins->setSelectionMode(QAbstractItemView::SingleSelection);
  Plugins->setEditTriggers(QAbstractItemView::NoEditTriggers);
  // Measure the translated headings before loading the catalog. A long
  // plugin name may elide, but the first column must not disappear.
  Plugins->ensurePolished();
  auto *Header = Plugins->header();
  Header->ensurePolished();
  Header->setStretchLastSection(false);
  Header->setMinimumSectionSize(Header->sectionSizeHint(0));
  Header->resizeSections(QHeaderView::ResizeToContents);
  Plugins->setMinimumWidth(Header->length() + 2 * Plugins->frameWidth() +
                           Plugins->style()->pixelMetric(
                               QStyle::PM_ScrollBarExtent, nullptr, Plugins));
  Header->setSectionResizeMode(0, QHeaderView::Stretch);
  for (int Column = 1; Column < Plugins->columnCount(); ++Column)
    Header->setSectionResizeMode(Column, QHeaderView::ResizeToContents);
  Empty = emptyStateLabel(*Plugins, {});
  Details = new QPlainTextEdit(Splitter);
  Details->setObjectName(QStringLiteral("pluginManagerDetails"));
  Details->setAccessibleName(tr("Selected plugin details"));
  Details->setReadOnly(true);
  connect(&Theme::instance(), &Theme::changed, this,
          [this] { styleMetadata(*Details, Details->extraSelections()); });
  Details->setPlaceholderText(tr("Select a plugin to see its manifest, "
                                 "activation and diagnostics."));
  Splitter->setStretchFactor(0, 1);
  Splitter->setStretchFactor(1, 1);
  Layout->addWidget(Splitter, 1);
  Status = new QLabel(this);
  Status->setObjectName(QStringLiteral("pluginManagerStatus"));
  Status->setProperty("statusLine", true);
  Status->setWordWrap(true);
  Status->setText(tr("Import a plugin manifest to add workbench commands or "
                     "views."));
  auto *Footer = new QHBoxLayout;
  Footer->addWidget(Status, 1);
  auto *Close = new QDialogButtonBox(QDialogButtonBox::Close, this);
  connect(Close, &QDialogButtonBox::rejected, this, &QDialog::reject);
  Footer->addWidget(Close);
  Layout->addLayout(Footer);
  // Return in the filter would otherwise open the import chooser.  Importing
  // is still what the window is for, as its own line of help says.
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*Import);

  connect(Import, &QPushButton::clicked, this, [this] {
    const auto Path = QFileDialog::getOpenFileName(
        this, tr("Import plugin"), {}, tr("Plugin manifests (*.json)"));
    if (Path.isEmpty())
      return;
    QString Error;
    if (!this->Services.installPlugin(Path, Error))
      Status->setText(Error);
    else
      Status->setText(tr("Plugin imported: %1").arg(Path));
  });
  connect(Toggle, &QPushButton::clicked, this, [this] {
    const auto Id = selectedId();
    for (const auto &Installation : this->Services.pluginInstallations())
      if (Installation.Id == Id) {
        changeEnabled(!Installation.Enabled);
        break;
      }
  });
  connect(Retry, &QPushButton::clicked, this, [this] { changeEnabled(true); });
  connect(Uninstall, &QPushButton::clicked, this, [this] {
    const auto Id = selectedId();
    if (Id.isEmpty())
      return;
    this->Services.uninstallPlugin(Id);
    Status->setText(this->Services.jobs().retiring(Id)
                        ? tr("Installation removed; active work is stopping.")
                        : tr("Installation removed. Plugin files and task "
                             "artifacts are kept."));
  });
  connect(Location, &QPushButton::clicked, this, [this] {
    const auto Id = selectedId();
    for (const auto &Installation : this->Services.pluginInstallations())
      if (Installation.Id == Id &&
          !QDesktopServices::openUrl(
              QUrl::fromLocalFile(QFileInfo(Installation.Path).absolutePath())))
        Status->setText(tr("Could not open the plugin folder."));
  });
  connect(Filter, &QLineEdit::textChanged, this,
          &PluginManagerDialog::filterPlugins);
  connect(Plugins, &QTreeWidget::currentItemChanged, this,
          &PluginManagerDialog::selectPlugin);
  connect(&Services, &PluginServices::pluginsChanged, this,
          &PluginManagerDialog::refresh);
  refresh();
}

QString PluginManagerDialog::selectedId() const {
  const auto *Item = Plugins->currentItem();
  return Item ? Item->data(0, Qt::UserRole).toString() : QString();
}

void PluginManagerDialog::refresh() {
  const QSignalBlocker Blocker(Plugins);
  Plugins->clear();
  for (const auto &Installation : Services.pluginInstallations()) {
    const auto State = Services.jobs().retiring(Installation.Id)
                           ? tr("Stopping")
                       : !Services.jobs().componentOwner(Installation.Id) &&
                               !Installation.Diagnostic.isEmpty()
                           ? tr("Unavailable")
                           : activationText(Services.jobs(), Installation.Id);
    auto *Item = new QTreeWidgetItem(
        Plugins, {Installation.Name, Installation.Version,
                  Installation.Enabled ? tr("Yes") : tr("No"), State});
    Item->setData(0, Qt::UserRole, Installation.Id);
    Item->setIcon(0, rowIcon(QStringLiteral("extensions")));
    Item->setData(0, Qt::UserRole + 1, Installation.Path);
    Item->setToolTip(0,
                     Installation.Id + QLatin1Char('\n') + Installation.Path);
  }
  // Filtering to zero must not move the field while the user types.
  const bool HasPlugins = Plugins->topLevelItemCount() != 0;
  for (auto *Button : {Toggle, Retry, Uninstall, Location})
    Button->setVisible(HasPlugins);
  Plugins->setHeaderHidden(!HasPlugins);
  filterPlugins();
  selectPlugin();
}

void PluginManagerDialog::filterPlugins() {
  const auto Text = Filter->text().trimmed();
  QTreeWidgetItem *Visible = nullptr;
  for (int Row = 0; Row < Plugins->topLevelItemCount(); ++Row) {
    auto *Item = Plugins->topLevelItem(Row);
    const auto Search = Item->text(0) + QLatin1Char('\n') +
                        Item->data(0, Qt::UserRole).toString() +
                        QLatin1Char('\n') +
                        Item->data(0, Qt::UserRole + 1).toString();
    Item->setHidden(!Search.contains(Text, Qt::CaseInsensitive));
    if (!Item->isHidden() &&
        (!Visible || Item->data(0, Qt::UserRole).toString() == LastVisibleId))
      Visible = Item;
  }
  // Hiding a row leaves it current in Qt. Never let a command act on it.
  // Keep the last visible ID across zero results, not a hidden selection.
  if (Plugins->currentItem() != Visible)
    Plugins->setCurrentItem(Visible);
  if (!Visible)
    Empty->setText(Text.isEmpty() ? tr("No plugins installed")
                                  : tr("No matching plugins"));
  Empty->setVisible(!Visible);
}

void PluginManagerDialog::selectPlugin() {
  const auto Id = selectedId();
  Toggle->setEnabled(false);
  Retry->setEnabled(false);
  Uninstall->setEnabled(!Id.isEmpty());
  Uninstall->setToolTip(tr("Remove the saved registration. Plugin files and "
                           "task artifacts are kept."));
  Location->setEnabled(!Id.isEmpty());
  Details->setExtraSelections({});
  Details->clear();
  Details->setVisible(!Id.isEmpty());
  if (Id.isEmpty())
    return;
  LastVisibleId = Id;
  for (const auto &Installation : Services.pluginInstallations()) {
    if (Installation.Id != Id)
      continue;
    auto &Jobs = Services.jobs();
    const bool Stopping = Jobs.retiring(Id);
    Uninstall->setEnabled(Installation.Installed && !Installation.Bundled);
    if (Installation.Bundled)
      Uninstall->setToolTip(
          tr("This plugin ships with NeverD. Use Disable to turn it off."));
    Toggle->setIcon(icon(Installation.Enabled ? QStringLiteral("undefine")
                                              : QStringLiteral("entry")));
    Toggle->setText(Installation.Enabled ? tr("Disable") : tr("Enable"));
    Toggle->setEnabled(Installation.Installed && !Stopping);
    Retry->setEnabled(Installation.Installed && Installation.Enabled &&
                      !Stopping && !Jobs.componentOwner(Id));
    const auto State = Jobs.catalog().snapshot(Id.toStdString());
    QString Type = tr("Unknown");
    if (State && State->Declaration)
      Type = State->Declaration->GuiLibrary.empty() ? tr("External process")
                                                    : tr("Native GUI");
    // Keep the details selectable as plain text. Group short fields so
    // diagnostics and the full manifest path do not fall below the fold.
    const auto Sep = QStringLiteral("  ·  ");
    QTextCursor Cursor(Details->document());
    QTextCharFormat Heading;
    Heading.setFontWeight(QFont::DemiBold);
    Heading.setProperty(QTextFormat::FontSizeAdjustment, 1);
    Cursor.insertText(tr("Plugin: %1").arg(Installation.Name), Heading);
    const int VersionStart = Cursor.position();
    Cursor.insertText(
        Sep + tr("Version: %1").arg(leftToRight(Installation.Version)) + Sep +
            tr("ID: %1").arg(leftToRight(Id)),
        QTextCharFormat{});
    const int VersionEnd = Cursor.position();
    QStringList Lines{
        tr("Enabled on startup: %1")
            .arg(Installation.Enabled ? tr("Yes") : tr("No")) +
        Sep + tr("Activation: %1").arg(Plugins->currentItem()->text(3))};
    if (!Installation.Diagnostic.isEmpty())
      Lines.append(tr("Diagnostic: %1").arg(Installation.Diagnostic));
    if (Stopping)
      Lines.append(
          tr("Waiting for task exit and accepted publication cleanup."));
    Lines.append(tr("Type: %1").arg(Type));
    if (Installation.Bundled)
      Lines.last() += Sep + tr("Source: Bundled with NeverD");
    Lines.append(tr("Manifest: %1").arg(leftToRight(Installation.Path)));
    Cursor.insertText(QLatin1Char('\n') + Lines.join(QLatin1Char('\n')));
    const int MetadataStart = Cursor.position();
    QStringList Metadata;
    if (const auto Owner = Jobs.componentOwner(Id))
      if (const auto Snapshot = Jobs.host().snapshot(*Owner))
        Metadata.append(tr("Component generation: %1").arg(Snapshot->Id) + Sep +
                        tr("Registrations: %1; active invocations: %2")
                            .arg(Snapshot->Registrations)
                            .arg(Snapshot->Invocations));
    if (const auto Descriptor = Jobs.plugin(Id))
      Metadata.append(tr("Declared read services: %1")
                          .arg(Descriptor->queries.isEmpty()
                                   ? QStringLiteral("—")
                                   : Descriptor->queries.join(", ")));
    if (!Metadata.isEmpty())
      Cursor.insertText(QStringLiteral("\n\n") +
                        Metadata.join(QLatin1Char('\n')));

    const auto Span = [&](int Start, int End) {
      QTextEdit::ExtraSelection Selection;
      Selection.cursor = Cursor;
      Selection.cursor.setPosition(Start);
      Selection.cursor.setPosition(End, QTextCursor::KeepAnchor);
      return Selection;
    };
    QList<QTextEdit::ExtraSelection> Spans{Span(VersionStart, VersionEnd)};
    if (!Metadata.isEmpty())
      Spans.append(Span(MetadataStart, Cursor.position()));
    styleMetadata(*Details, Spans);
    Details->moveCursor(QTextCursor::Start);
    break;
  }
}

void PluginManagerDialog::changeEnabled(bool Enabled) {
  const auto Id = selectedId();
  if (Id.isEmpty())
    return;
  QString Error;
  if (!Services.setPluginEnabled(Id, Enabled, Error))
    Status->setText(Error);
  else
    Status->setText(Enabled ? tr("Plugin enabled.")
                            : tr("Plugin disabled. Its installation is kept; "
                                 "active work is cancelled."));
}
} // namespace neverd::gui
