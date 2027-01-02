//===- PluginManagerDialog.cpp - Installed plugin management --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Installation controls consume the existing Session adapter and NPH owners.
//===----------------------------------------------------------------------===//

#include "PluginManagerDialog.h"

#include "../ProcessorRegistry.h"
#include "../ResourceLimits.h"
#include "BidiText.h"
#include "DialogReturnKey.h"
#include "EmptyState.h"
#include "FlowLayout.h"
#include "IconLabel.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "PluginServices.h"
#include "RecordDetails.h"
#include "SecondaryTextDelegate.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QAbstractItemView>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTextDocument>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <optional>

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

// Keep the catalog columns still while filtering. Qt paints a full-height
// thumb even on a disabled, always-on bar. Leave only the gutter then.
class CatalogScrollBar final : public QScrollBar {
public:
  CatalogScrollBar() : QScrollBar(Qt::Vertical) {
    setEnabled(false);
    connect(this, &QScrollBar::rangeChanged, this,
            [this](int Min, int Max) { setEnabled(Min < Max); });
  }

protected:
  void paintEvent(QPaintEvent *Event) override {
    if (minimum() < maximum())
      QScrollBar::paintEvent(Event);
  }
};

class VersionDelegate final : public QStyledItemDelegate {
public:
  using QStyledItemDelegate::QStyledItemDelegate;

  QSize sizeHint(const QStyleOptionViewItem &Option,
                 const QModelIndex &Index) const override {
    // A build identifier can be longer than the entire list. Never let it
    // push the activation state offscreen. The details keep the full value.
    auto Size = QStyledItemDelegate::sizeHint(Option, Index);
    if (Option.widget)
      Size.setWidth(std::min(Size.width(), Option.widget->width() /
                                               Index.model()->columnCount()));
    return Size;
  }

protected:
  void initStyleOption(QStyleOptionViewItem *Option,
                       const QModelIndex &Index) const override {
    QStyledItemDelegate::initStyleOption(Option, Index);
    Option->palette.setColor(QPalette::Text,
                             Theme::instance().chrome("SecondaryText"));
    Option->text = leftToRight(Option->text);
  }
};

// Show why a name matched without replacing it. A path may be much longer
// than the column; keep the component(s) containing the literal query.
QString matchingAlias(const QString &Text, const QString &Id,
                      const QString &Path) {
  if (Id.contains(Text, Qt::CaseInsensitive))
    return Id;
  const auto At = Path.indexOf(Text, 0, Qt::CaseInsensitive);
  if (At < 0)
    return {};
  const auto Start = Path.left(At).lastIndexOf(QLatin1Char('/')) + 1;
  const auto End = Path.indexOf(QLatin1Char('/'), At + Text.size());
  return Path.mid(Start, End < 0 ? -1 : End - Start);
}

std::optional<QJsonArray> readProcessors(const QString &Path,
                                         const QString &Bundled) {
  QFile File(Path);
  if (!File.exists())
    return QJsonArray{};
  if (!File.open(QIODevice::ReadOnly) ||
      File.size() > limits::gui::kEngineClientMaxFrame)
    return std::nullopt;
  const auto Registry = QJsonDocument::fromJson(File.readAll()).object();
  if (Registry.value("version").toInt() != 1 ||
      !Registry.value("plugins").isArray())
    return std::nullopt;
  QJsonArray Entries;
  // Older installations manually registered the now-retired SDK example.
  const auto Previous = Bundled.isEmpty()
                            ? QString()
                            : QDir::cleanPath(QFileInfo(Bundled).dir().filePath(
                                  "../../../sdk/python/examples/zenella.py"));
  for (const auto &Value : Registry.value("plugins").toArray()) {
    const auto Entry = Value.toObject();
    const auto Name = Entry.value("path").toString();
    if (!Entry.value("enabled").isBool())
      return std::nullopt;
    if (Entry.contains("bundled")) {
      if (Entry.contains("path") ||
          Entry.value("bundled").toString() != QLatin1String("Zenella"))
        return std::nullopt;
    } else if (!QDir::isAbsolutePath(Name) ||
               !Name.endsWith(QLatin1String(".py")) ||
               Name.contains(QChar::Null)) {
      return std::nullopt;
    } else if (Name == Bundled || Name == Previous) {
      Entries.append(QJsonObject{{"bundled", "Zenella"},
                                 {"enabled", Entry.value("enabled")}});
      continue;
    }
    Entries.append(Entry);
  }
  return Entries;
}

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
  auto *Processor = new QPushButton(tr("Register processor…"), Commands);
  Processor->setObjectName(QStringLiteral("pluginManagerProcessor"));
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

  // On a narrow window, wrap the selection actions as a group before
  // breaking up either row of commands.
  auto *Registration = new FlowLayout;
  Registration->addWidget(Import);
  styleCommandButton(*Processor, QStringLiteral("symbol_file"));
  Registration->addWidget(Processor);
  auto *Selection = new FlowLayout;
  for (auto *Button : {Toggle, Retry, Uninstall, Location}) {
    Button->setFlat(true);
    Selection->addWidget(Button);
  }
  Buttons->setHorizontalSpacing(2 * Layout->spacing());
  Buttons->addLayout(Registration);
  Buttons->addLayout(Selection);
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
  Plugins->setProperty("readPanel", true);
  Plugins->setVerticalScrollBar(new CatalogScrollBar);
  Plugins->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  Plugins->setAccessibleName(tr("Installed plugins"));
  Plugins->setHeaderLabels(
      {tr("Plugin"), tr("Version"), tr("Enabled"), tr("Activation")});
  Plugins->setRootIsDecorated(false);
  // Related plugins and builds often differ only in the target suffix.
  Plugins->setTextElideMode(Qt::ElideMiddle);
  Plugins->headerItem()->setTextAlignment(2, Qt::AlignCenter);
  Plugins->setAllColumnsShowFocus(true);
  Names = new SecondaryTextDelegate(std::nullopt, Plugins,
                                    SecondaryTextDelegate::Hint::MatchedSource);
  Plugins->setItemDelegateForColumn(0, Names);
  Plugins->setItemDelegateForColumn(1, new VersionDelegate(Plugins));
  navigateFromFilter(*Filter, *Plugins);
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
  Details = new RecordDetails(Splitter);
  Details->setObjectName(QStringLiteral("pluginManagerDetails"));
  Details->setAccessibleName(tr("Selected plugin details"));
  Details->setPlaceholderText(tr("Select a plugin to see its manifest, "
                                 "activation and diagnostics."));
  Splitter->setStretchFactor(0, 1);
  Splitter->setStretchFactor(1, 1);
  Layout->addWidget(Splitter, 1);
  StatusIcon = new IconLabel({}, this);
  StatusIcon->setObjectName(QStringLiteral("pluginManagerStatusIcon"));
  Status = new QLabel(this);
  Status->setObjectName(QStringLiteral("pluginManagerStatus"));
  Status->setTextFormat(Qt::PlainText);
  Status->setProperty("statusLine", true);
  Status->setWordWrap(true);
  showStatus(Notice::Hint,
             tr("Import a workbench manifest or register a trusted "
                "Python processor for Open file."));
  auto *Message = new QHBoxLayout;
  Message->addWidget(StatusIcon, 0, Qt::AlignTop);
  Message->addWidget(Status, 1);
  auto *Footer = new QHBoxLayout;
  Footer->addLayout(Message, 1);
  Footer->setAlignment(Message, Qt::AlignVCenter);
  auto *Close = new QDialogButtonBox(QDialogButtonBox::Close, this);
  connect(Close, &QDialogButtonBox::rejected, this, &QDialog::reject);
  Footer->addWidget(Close);
  Layout->addLayout(Footer);
  // Return in the filter would otherwise open the import chooser.  Importing
  // is still what the window is for, as its own line of help says.
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*Import);

  // Keep adjacent commands still while browsing enabled and disabled rows.
  const int DisableWidth = Toggle->sizeHint().width();
  Toggle->setText(tr("Enable"));
  Toggle->setMinimumWidth(std::max(DisableWidth, Toggle->sizeHint().width()));

  connect(Processor, &QPushButton::clicked, this,
          &PluginManagerDialog::registerProcessor);
  connect(Import, &QPushButton::clicked, this, [this] {
    const auto Path = QFileDialog::getOpenFileName(
        this, tr("Import plugin"), {}, tr("Plugin manifests (*.json)"));
    if (Path.isEmpty())
      return;
    QString Error;
    if (!this->Services.installPlugin(Path, Error))
      showStatus(Notice::Error, Error);
    else
      showStatus(Notice::Success, tr("Plugin imported: %1").arg(Path));
  });
  connect(Toggle, &QPushButton::clicked, this, [this] {
    if (const auto Path = processorPath(); !Path.isEmpty()) {
      changeProcessor(
          Path, !Plugins->currentItem()->data(0, Qt::UserRole + 3).toBool());
      return;
    }
    const auto Id = selectedId();
    for (const auto &Installation : this->Services.pluginInstallations())
      if (Installation.Id == Id) {
        changeEnabled(!Installation.Enabled);
        break;
      }
  });
  connect(Retry, &QPushButton::clicked, this, [this] { changeEnabled(true); });
  connect(Uninstall, &QPushButton::clicked, this, [this] {
    if (const auto Path = processorPath(); !Path.isEmpty()) {
      changeProcessor(Path, false, true);
      return;
    }
    const auto Id = selectedId();
    if (Id.isEmpty())
      return;
    this->Services.uninstallPlugin(Id);
    showStatus(Notice::Success,
               this->Services.jobs().retiring(Id)
                   ? tr("Installation removed; active work is stopping.")
                   : tr("Installation removed. Plugin files and task "
                        "artifacts are kept."));
  });
  connect(Location, &QPushButton::clicked, this, [this] {
    if (const auto Path = processorPath(); !Path.isEmpty()) {
      if (!QDesktopServices::openUrl(
              QUrl::fromLocalFile(QFileInfo(Path).absolutePath())))
        showStatus(Notice::Error, tr("Could not open the plugin folder."));
      return;
    }
    const auto Id = selectedId();
    for (const auto &Installation : this->Services.pluginInstallations())
      if (Installation.Id == Id &&
          !QDesktopServices::openUrl(
              QUrl::fromLocalFile(QFileInfo(Installation.Path).absolutePath())))
        showStatus(Notice::Error, tr("Could not open the plugin folder."));
  });
  connect(Filter, &QLineEdit::textChanged, this,
          &PluginManagerDialog::filterPlugins);
  connect(Plugins, &QTreeWidget::currentItemChanged, this,
          &PluginManagerDialog::selectPlugin);
  connect(&Services, &PluginServices::pluginsChanged, this,
          &PluginManagerDialog::refresh);
  refresh();
  if (Plugins->topLevelItemCount())
    Filter->setFocus();
}

QString PluginManagerDialog::selectedId() const {
  const auto *Item = Plugins->currentItem();
  return Item ? Item->data(0, Qt::UserRole).toString() : QString();
}

QString PluginManagerDialog::processorPath() const {
  const auto *Item = Plugins->currentItem();
  return Item ? Item->data(0, Qt::UserRole + 2).toString() : QString();
}

void PluginManagerDialog::registerProcessor() {
  const auto Picked = QFileDialog::getOpenFileName(
      this, tr("Register processor"), {}, tr("Python processors (*.py)"));
  if (Picked.isEmpty())
    return;
  const auto Path = QFileInfo(Picked).canonicalFilePath();
  if (!QFileInfo(Path).isFile() || !Path.endsWith(QLatin1String(".py"))) {
    showStatus(Notice::Error, tr("Choose an existing Python processor file."));
    return;
  }
  if (Path == Services.bundledZenella()) {
    Filter->clear();
    changeProcessor(Path, true);
    return;
  }
  QMessageBox Trust(QMessageBox::Warning, tr("Trust this processor?"),
                    tr("NeverD will run this Python file in analysis workers "
                       "when identifying and opening files. It can read and "
                       "write files with your permissions. Only register "
                       "code and locations you trust."),
                    QMessageBox::Yes | QMessageBox::Cancel, this);
  Trust.setInformativeText(Path);
  Trust.setDefaultButton(QMessageBox::Cancel);
  if (Trust.exec() == QMessageBox::Yes) {
    Filter->clear();
    changeProcessor(Path, true);
  }
}

void PluginManagerDialog::changeProcessor(const QString &Path, bool Enabled,
                                          bool Remove) {
  const auto File = processorRegistryFile();
  // Another window may have changed the list. Never replace unreadable
  // settings or a newer registry format with an empty list.
  const auto &Bundled = Services.bundledZenella();
  const auto Processors = readProcessors(File, Bundled);
  if (!Processors) {
    showStatus(Notice::Error,
               tr("Cannot read processor settings: %1").arg(File));
    return;
  }
  const auto Dir = QFileInfo(File).absolutePath();
  QSaveFile Output(File);
  if (!QDir::isAbsolutePath(File) || !QDir().mkpath(Dir) ||
      !Output.open(QIODevice::WriteOnly)) {
    showStatus(Notice::Error,
               tr("Cannot write processor settings: %1").arg(File));
    return;
  }
  QJsonArray Updated;
  const bool Official = Path == Bundled;
  for (const auto &Item : *Processors) {
    const auto Row = Item.toObject();
    if (Official ? !Row.contains("bundled")
                 : Row.value("path").toString() != Path)
      Updated.append(Item);
  }
  if (Official && !Enabled)
    Updated.append(QJsonObject{{"bundled", "Zenella"}, {"enabled", false}});
  else if (!Official && !Remove)
    Updated.append(QJsonObject{{"path", Path}, {"enabled", Enabled}});
  const auto Bytes =
      QJsonDocument(QJsonObject{{"version", 1}, {"plugins", Updated}})
          .toJson(QJsonDocument::Indented);
  if (Bytes.size() > limits::gui::kEngineClientMaxFrame ||
      Output.write(Bytes) != Bytes.size() || !Output.commit()) {
    showStatus(Notice::Error,
               tr("Cannot write processor settings: %1").arg(File));
    return;
  }
  if (!Remove)
    LastVisibleId = Path;
  refresh();
  showStatus(Notice::Success, tr("Processor settings saved. They apply the "
                                 "next time you open a file."));
}

void PluginManagerDialog::showStatus(Notice Kind, const QString &Text) {
  StatusIcon->setIcon(
      icon(Kind == Notice::Error     ? QStringLiteral("message_critical")
           : Kind == Notice::Success ? QStringLiteral("copied")
                                     : QStringLiteral("message_information")));
  setStatusTone(*Status,
                Kind == Notice::Error ? QStringLiteral("error") : QString());
  setStatusMessage(*Status, *StatusIcon, Text);
}

void PluginManagerDialog::refresh() {
  const QSignalBlocker Blocker(Plugins);
  Plugins->clear();
  for (const auto &Installation : Services.pluginInstallations()) {
    auto &Jobs = Services.jobs();
    const bool Unavailable = !Installation.Diagnostic.isEmpty() &&
                             !Jobs.retiring(Installation.Id) &&
                             !Jobs.componentOwner(Installation.Id);
    const auto State =
        Unavailable ? tr("Unavailable") : activationText(Jobs, Installation.Id);
    const auto Version = Installation.Version.isEmpty() ? QStringLiteral("—")
                                                        : Installation.Version;
    auto *Item = new QTreeWidgetItem(
        Plugins, {Installation.Name, Version,
                  Installation.Enabled ? tr("Yes") : tr("No"), State});
    Item->setTextAlignment(2, Qt::AlignCenter);
    Item->setData(0, Qt::UserRole, Installation.Id);
    Item->setIcon(0, Unavailable ? icon(QStringLiteral("message_warning"))
                                 : rowIcon(QStringLiteral("extensions")));
    Item->setData(0, Qt::UserRole + 1, Installation.Path);
    const auto Source = leftToRight(Installation.Id) + QLatin1Char('\n') +
                        leftToRight(Installation.Path);
    Item->setToolTip(0, Qt::convertFromPlainText(Source));
    Item->setToolTip(1, Qt::convertFromPlainText(Version));
    Item->setData(0, Qt::AccessibleDescriptionRole, Source);
  }
  const auto File = processorRegistryFile();
  const auto &Bundled = Services.bundledZenella();
  const auto Processors = readProcessors(File, Bundled);
  if (!Processors)
    showStatus(Notice::Error,
               tr("Cannot read processor settings: %1").arg(File));
  auto AddProcessor = [&](const QString &Path, bool Enabled) {
    const auto Name = Path == Bundled ? QStringLiteral("Zenella")
                                      : QFileInfo(Path).fileName();
    auto *Item = new QTreeWidgetItem(
        Plugins, {Name, QStringLiteral("—"), Enabled ? tr("Yes") : tr("No"),
                  !QFileInfo::exists(Path) ? tr("Unavailable")
                  : Enabled                ? tr("On file open")
                                           : tr("Inactive")});
    Item->setData(0, Qt::UserRole, Path);
    Item->setData(0, Qt::UserRole + 1, Path);
    Item->setData(0, Qt::UserRole + 2, Path);
    Item->setData(0, Qt::UserRole + 3, Enabled);
    Item->setTextAlignment(2, Qt::AlignCenter);
    Item->setIcon(0, QFileInfo::exists(Path)
                         ? rowIcon(QStringLiteral("extensions"))
                         : icon(QStringLiteral("message_warning")));
    Item->setToolTip(0, Qt::convertFromPlainText(leftToRight(Path)));
    Item->setData(0, Qt::AccessibleDescriptionRole, leftToRight(Path));
  };
  bool Active = true;
  for (const auto &Value : Processors.value_or(QJsonArray{})) {
    const auto Row = Value.toObject();
    const bool Enabled = Row.value("enabled").toBool();
    if (Row.contains("bundled"))
      Active = Enabled;
    else
      AddProcessor(Row.value("path").toString(), Enabled);
  }
  if (Processors && !Bundled.isEmpty())
    AddProcessor(Bundled, Active);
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
  Names->setSearchWords(Text.isEmpty() ? QStringList{} : QStringList{Text});
  // A different part of the same visible names may now match.
  Plugins->viewport()->update();
  QTreeWidgetItem *Visible = nullptr;
  for (int Row = 0; Row < Plugins->topLevelItemCount(); ++Row) {
    auto *Item = Plugins->topLevelItem(Row);
    const auto Id = Item->data(0, Qt::UserRole).toString();
    const bool ByName = Item->text(0).contains(Text, Qt::CaseInsensitive);
    const auto Alias =
        ByName ? QString()
               : matchingAlias(Text, Id,
                               Item->data(0, Qt::UserRole + 1).toString());
    Item->setData(0, SecondaryTextDelegate::SearchAliasRole, Alias);
    Item->setHidden(!ByName && Alias.isEmpty());
    if (!Item->isHidden() && (!Visible || Id == LastVisibleId))
      Visible = Item;
  }
  // Hiding a row leaves it current in Qt. Never let a command act on it.
  // Keep the last visible ID across zero results, not a hidden selection.
  if (Plugins->currentItem() != Visible)
    Plugins->setCurrentItem(Visible);
  else if (Visible && !Plugins->viewport()->rect().intersects(
                          Plugins->visualItemRect(Visible)))
    Plugins->scrollToItem(Visible, QAbstractItemView::PositionAtCenter);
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
  Details->setVisible(!Id.isEmpty());
  if (Id.isEmpty()) {
    Details->clearRecord();
    return;
  }
  LastVisibleId = Id;
  if (const auto Path = processorPath(); !Path.isEmpty()) {
    const bool Enabled =
        Plugins->currentItem()->data(0, Qt::UserRole + 3).toBool();
    Toggle->setEnabled(true);
    Toggle->setIcon(
        icon(Enabled ? QStringLiteral("undefine") : QStringLiteral("entry")));
    Toggle->setText(Enabled ? tr("Disable") : tr("Enable"));
    const bool Official = Path == Services.bundledZenella();
    Uninstall->setEnabled(!Official);
    if (Official)
      Uninstall->setToolTip(
          tr("This plugin ships with NeverD. Use Disable to turn it off."));
    Details->setRecord(
        tr("Plugin: %1").arg(Plugins->currentItem()->text(0)),
        Official ? QLatin1Char('\n') + tr("Source: Bundled with NeverD")
                 : QString(),
        QLatin1Char('\n') + tr("Type: Python processor\nFile: %1\n"
                               "Registered architectures appear in Open file. "
                               "The processor supplies disassembly and, when "
                               "supported, the graph and F5 pseudocode.")
                                .arg(leftToRight(Path)),
        {});
    return;
  }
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
    // An unreadable manifest has only the saved ID, not a name or version.
    const auto Identifier = tr("ID: %1").arg(leftToRight(Id));
    const bool IdOnly = Installation.Name == Id;
    QString Lead;
    if (!Installation.Version.isEmpty())
      Lead += Sep + tr("Version: %1").arg(leftToRight(Installation.Version));
    if (!IdOnly)
      Lead += Sep + Identifier;
    Details->setRecord(
        IdOnly ? Identifier : tr("Plugin: %1").arg(Installation.Name), Lead,
        QLatin1Char('\n') + Lines.join(QLatin1Char('\n')),
        Metadata.isEmpty()
            ? QString()
            : QStringLiteral("\n\n") + Metadata.join(QLatin1Char('\n')));
    return;
  }
  Details->clearRecord();
}

void PluginManagerDialog::changeEnabled(bool Enabled) {
  const auto Id = selectedId();
  if (Id.isEmpty())
    return;
  QString Error;
  if (!Services.setPluginEnabled(Id, Enabled, Error))
    showStatus(Notice::Error, Error);
  else
    showStatus(Notice::Success,
               Enabled ? tr("Plugin enabled.")
                       : tr("Plugin disabled. Its installation is kept; "
                            "active work is cancelled."));
}
} // namespace neverd::gui
