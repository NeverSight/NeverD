#include "LoadFileDialog.h"

#include "../Config.h"
#include "Address.h"
#include "DesktopFonts.h"
#include "ElidedLabel.h"
#include "IconLabel.h"
#include "Icons.h"
#include "Language.h"
#include "LoadHeading.h"
#include "ScreenRoom.h"
#include "WorkbenchStyle.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QPushButton>
#include <QScreen>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QStyle>
#include <QTextDocument>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace neverd::gui {
namespace {

struct ProcessorFamily {
  const char *id, *name;
};
constexpr ProcessorFamily Families[] = {
#define NEVERD_PROCESSOR_FAMILY(Id, Name) {#Id, Name},
#include "Processors.def"
};

struct Processor {
  const char *family, *shortName, *name;
  bool binary;
};
constexpr Processor Processors[] = {
#define NEVERD_PROCESSOR(Family, ShortName, Name, Binary)                      \
  {#Family, ShortName, Name, Binary},
#include "Processors.def"
};

/// The list shows this many rows before it scrolls.
constexpr int ListedRows = 5;
/// Whether a processor list item can read a binary file.
constexpr int BinaryRole = Qt::UserRole + 1;
constexpr int PluginRole = Qt::UserRole + 2;

// The format list is only as tall as its rows. Measure with the current
// font, not the font that happened to be set before the dialog was polished.
class FormatList final : public QListWidget {
public:
  using QListWidget::QListWidget;

  QSize sizeHint() const override {
    const int shown = std::min(count(), ListedRows);
    int height = 2 * frameWidth();
    for (int row = 0; row < shown; ++row)
      height += sizeHintForRow(row);
    return {QListWidget::sizeHint().width(), height};
  }

  QSize minimumSizeHint() const override {
    return {QListWidget::minimumSizeHint().width(), sizeHint().height()};
  }
};

std::optional<QJsonObject> parseArmModes(const QString &text) {
  QJsonObject modes;
  if (text.trimmed().isEmpty())
    return modes;
  for (const auto &pair : text.split(QLatin1Char(','))) {
    const auto parts = pair.split(QLatin1Char(':'));
    if (parts.size() != 2)
      return std::nullopt;
    const auto address = parseAddress(parts.front());
    const auto mode = parts.back().trimmed().toLower();
    if (!address ||
        (mode != QLatin1String("arm") && mode != QLatin1String("thumb")) ||
        modes.contains(hexAddress(*address)))
      return std::nullopt;
    modes.insert(hexAddress(*address), mode);
  }
  return modes;
}

} // namespace

LoadFileDialog::LoadFileDialog(const QString &path, const QJsonArray &rows,
                               QWidget *parent)
    : WrappingDialog(parent), rows_(rows) {
  setWindowTitle(tr("Load a new file"));
  auto *layout = new QVBoxLayout(this);
  // A window minimum would override wider, translated option groups.
  // Give the layout its floor before polishing attaches the title bar.
  const auto margins = layout->contentsMargins();
  layout->addStrut(::neverd::limits::gui_config::kLoadFileDialogDialogWidth -
                   margins.left() - margins.right());

  // A long folder must not displace the file name. Keep the name out of
  // the label with the access key: ampersands in a file are literal.
  const QFileInfo file(path);
  auto *name = new ElidedLabel(this);
  name->setObjectName(QStringLiteral("loadFileName"));
  name->setFullText(file.fileName());
  name->setToolTip(path);
  const bool archive =
      std::any_of(rows_.cbegin(), rows_.cend(), [](const QJsonValue &value) {
        return value.toObject().contains("archive_member");
      });
  auto *identity = addLoadHeading(*layout, *name,
                                  archive ? QStringLiteral("package")
                                          : QStringLiteral("file_load"));
  if (file.fileName() != path) {
    auto *folder = new ElidedLabel(this);
    folder->setObjectName(QStringLiteral("loadFileFolder"));
    folder->setProperty("statusLine", true);
    folder->setAlignment(name->alignment());
    folder->setFullText(QDir::toNativeSeparators(file.path()));
    identity->addWidget(folder);
  }

  // The loaders that read the file, as the engine lists them.
  auto *heading = new QLabel(tr("Load &as"), this);
  heading->setFont(fonts::emphasized(heading->font()));
  loaders_ = new FormatList(this);
  loaders_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  loaders_->setObjectName(QStringLiteral("loaders"));
  loaders_->setProperty("readPanel", true);
  const int side = style()->pixelMetric(QStyle::PM_SmallIconSize);
  loaders_->setIconSize(QSize(side, side));
  // A long member path must not steal the fifth row for a horizontal
  // scrollbar. The leaf and format distinguish members with a shared path.
  loaders_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  loaders_->setTextElideMode(archive ? Qt::ElideLeft : Qt::ElideMiddle);
  loaders_->setToolTip(tr("The input file possibly has the listed formats"));
  heading->setBuddy(loaders_);
  for (const auto &value : rows_) {
    const auto row = value.toObject();
    const auto loader = row.value("loader").toString();
    QString text =
        row.value("format_display").toString(row.value("text").toString());
    if (loader == QLatin1String("plugin") && row.value("loadable").toBool())
      text += (row.value("lift").toBool() || row.value("graph_only").toBool())
                  ? tr(" [processor plugin]")
                  : tr(" [disassembly only]");
    else if (loader != QLatin1String("binary"))
      text += QStringLiteral(" [%1]").arg(loader);
    const auto glyph = loader == QLatin1String("binary")
                           ? QStringLiteral("operand_binary")
                           : QStringLiteral("symbol_file");
    auto *item = new QListWidgetItem(rowIcon(glyph), text, loaders_);
    if (!row.value("loadable").toBool()) {
      item->setFlags(item->flags() &
                     ~(Qt::ItemIsEnabled | Qt::ItemIsSelectable));
      item->setToolTip(row.value("reason").toString());
    } else if (loader == QLatin1String("plugin")) {
      item->setToolTip(row.value("description").toString());
    } else if (row.value("by_name").toBool()) {
      item->setToolTip(tr("Listed for the file's name alone; its contents do "
                          "not show this format"));
    } else {
      item->setToolTip(Qt::convertFromPlainText(text));
    }
  }
  // Keep each caption closer to its choices than to the previous section.
  auto *formats = new QVBoxLayout;
  formats->setSpacing(
      ::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing / 2);
  formats->addWidget(heading);
  formats->addWidget(loaders_);
  layout->addSpacing(formats->spacing());
  layout->addLayout(formats);

  // The processor the chosen loader reads the file as.
  processorHeading_ =
      new QLabel(tr("Processor t&ype (double-click to set)"), this);
  processorHeading_->setFont(fonts::emphasized(processorHeading_->font()));
  processors_ = new QTreeWidget(this);
  processors_->setObjectName(QStringLiteral("processors"));
  processors_->setProperty("readPanel", true);
  processors_->setColumnCount(2);
  processors_->setHeaderHidden(true);
  processorHeading_->setBuddy(processors_);
  for (const auto &family : Families) {
    auto *folder = new QTreeWidgetItem(
        processors_, {QCoreApplication::translate("Processors", family.name)});
    folder->setFlags(folder->flags() & ~Qt::ItemIsSelectable);
    for (const auto &processor : Processors)
      if (QLatin1String(processor.family) == QLatin1String(family.id)) {
        auto *item = new QTreeWidgetItem(
            folder, {QCoreApplication::translate("Processors", processor.name),
                     QString::fromLatin1(processor.shortName)});
        item->setData(0, Qt::UserRole,
                      QString::fromLatin1(processor.shortName));
        item->setData(0, BinaryRole, processor.binary);
      }
  }
  QMap<QString, QTreeWidgetItem *> plugins;
  for (const auto &value : rows_) {
    const auto row = value.toObject();
    const auto plugin = row.value("plugin").toString();
    if (plugin.isEmpty() || !row.value("loadable").toBool())
      continue;
    auto *&folder = plugins[plugin];
    if (!folder) {
      folder = new QTreeWidgetItem(processors_, {plugin});
      folder->setFlags(folder->flags() & ~Qt::ItemIsSelectable);
    }
    const auto id = row.value("processor").toString();
    auto *item = new QTreeWidgetItem(folder, {id, plugin});
    item->setData(0, Qt::UserRole, id);
    item->setData(0, PluginRole, plugin);
    item->setToolTip(0, row.value("description").toString());
  }
  processors_->expandAll();
  // Give translated descriptions the flexible column. Keep short names
  // together at the trailing edge instead of crowding long descriptions.
  processors_->header()->setStretchLastSection(false);
  processors_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  processors_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  auto *processorSection = new QVBoxLayout;
  processorSection->setSpacing(formats->spacing());
  processorSection->addWidget(processorHeading_);
  processorSection->addWidget(processors_, 1);
  layout->addLayout(processorSection);

  // A processor from the header is a fact. Line it up with the fields
  // that follow it, rather than leaving the value at the far window edge.
  placement_ = new QFormLayout;
  placement_->setRowWrapPolicy(QFormLayout::WrapLongRows);
  processorSummary_ = new QLabel(this);
  processorSummary_->setObjectName(QStringLiteral("loadProcessor"));
  processorSummary_->setTextFormat(Qt::PlainText);
  processorSummary_->setWordWrap(true);
  processorSummary_->setAlignment(QStyle::visualAlignment(
      layoutDirection(), Qt::AlignLeading | Qt::AlignVCenter));
  placement_->addRow(tr("Processor t&ype"), processorSummary_);
  placement_->labelForField(processorSummary_)->setProperty("statusLine", true);

  // Where a binary file's bytes map.
  const auto field = [this](const char *name, const QString &text,
                            const QString &placeholder) {
    auto *edit = new QLineEdit(text, this);
    edit->setObjectName(QLatin1String(name));
    edit->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
    edit->setPlaceholderText(placeholder);
    connect(edit, &QLineEdit::textChanged, this, &LoadFileDialog::update);
    return edit;
  };
  base_ = field("base", QStringLiteral("0x0"), {});
  offset_ = field("offset", QStringLiteral("0x0"), {});
  size_ = field("size", {}, tr("To the end of the file"));
  entry_ = field("entry", {}, tr("The image base"));
  base_->setToolTip(tr("Base address for loading the file"));
  offset_->setToolTip(tr("Where in the file the loaded bytes start"));
  size_->setToolTip(tr("How many bytes to load"));
  entry_->setToolTip(tr("Where execution starts"));
  placement_->addRow(tr("Image &base"), base_);
  placement_->addRow(tr("File &offset"), offset_);
  placement_->addRow(tr("Loading si&ze"), size_);
  placement_->addRow(tr("E&ntry point"), entry_);
  configuration_ = field("processorConfiguration", {}, {});
  placement_->addRow(tr("Processor options"), configuration_);
  // The conventions the code follows, read from the code unless chosen.
  platform_ = new QComboBox(this);
  platform_->setObjectName(QStringLiteral("platform"));
  platform_->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
  platform_->setToolTip(
      tr("The platform the code was built for, whose conventions it "
         "follows: how calls pass arguments, which registers they keep, and "
         "the sizes of C types"));
#define NEVERD_PLATFORM(ShortName, Name)                                       \
  platform_->addItem(QCoreApplication::translate("Platforms", Name),           \
                     QStringLiteral(ShortName));
#include "Processors.def"
  placement_->addRow(tr("&Platform"), platform_);
  armModes_ = field("armFunctionModes", {}, tr("0x1000:arm, 0x1010:thumb"));
  armModes_->setToolTip(tr("Optional instruction states for function entries "
                           "whose ARM or Thumb mode is missing."));
  // A partial example can hide the second mode. Give the editor its
  // example and text insets even when the caption needs a line of its own.
  armModes_->ensurePolished();
  armModes_->setMinimumWidth(armModes_->fontMetrics().horizontalAdvance(
      QStringLiteral("  %1  ").arg(armModes_->placeholderText())));
  placement_->addRow(tr("ARM/Thumb function modes"), armModes_);
  layout->addLayout(placement_);

  // What loading does besides reading the image.
  auto *groups = new QHBoxLayout;
  auto *analysisGroup = new QGroupBox(tr("Analysis"), this);
  auto *analysisLayout = new QVBoxLayout(analysisGroup);
  analysis_ = new QCheckBox(tr("&Enabled"), analysisGroup);
  analysis_->setObjectName(QStringLiteral("analysis"));
  analysis_->setChecked(true);
  analysis_->setToolTip(tr("If turned off, NeverD will not analyze the program "
                           "in idle time"));
  indicator_ = new QCheckBox(tr("In&dicator enabled"), analysisGroup);
  indicator_->setObjectName(QStringLiteral("indicator"));
  indicator_->setChecked(true);
  indicator_->setToolTip(
      tr("Display the analysis progress in the status line"));
  analysisLayout->addWidget(analysis_);
  analysisLayout->addWidget(indicator_);
  analysisLayout->addStretch();
  auto *optionsGroup = new QGroupBox(tr("Options"), this);
  auto *optionsLayout = new QVBoxLayout(optionsGroup);
  debugInfo_ = new QCheckBox(tr("Load debu&g information"), optionsGroup);
  debugInfo_->setObjectName(QStringLiteral("debugInfo"));
  debugInfo_->setChecked(true);
  debugInfo_->setToolTip(tr("Read the PDB, DWARF or linker map that belongs to "
                            "the input"));
  optionsLayout->addWidget(debugInfo_);
  optionsLayout->addStretch();
  groups->setSpacing(::neverd::limits::gui_config::kWorkbenchStyleDialogMargin);
  for (auto *group : {analysisGroup, optionsGroup}) {
    group->setProperty("optionSection", true);
    group->layout()->setContentsMargins(0, 0, 0, 0);
    groups->addWidget(group, 1);
  }

  // Explain the format or a rejected field here, before unrelated options.
  auto *feedback = new QHBoxLayout;
  note_ = new QLabel(this);
  note_->setObjectName(QStringLiteral("note"));
  note_->setProperty("statusLine", true);
  note_->setWordWrap(true);
  note_->setTextFormat(Qt::PlainText);
  noteIcon_ = new IconLabel({}, this);
  noteIcon_->setObjectName(QStringLiteral("loadNoteIcon"));
  feedback->addWidget(noteIcon_, 0, Qt::AlignTop);
  feedback->addWidget(note_, 1);
  layout->addLayout(feedback);
  layout->addLayout(groups);
  layout->addSpacing(formats->spacing());

  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  ok_ = buttons->button(QDialogButtonBox::Ok);
  ok_->setObjectName(QStringLiteral("ok"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  layout->addWidget(buttons);

  connect(loaders_, &QListWidget::itemSelectionChanged, this,
          &LoadFileDialog::select);
  connect(loaders_, &QListWidget::itemDoubleClicked, this,
          [this](QListWidgetItem *item) {
            if ((item->flags() & Qt::ItemIsEnabled) && ok_->isEnabled())
              accept();
          });
  connect(processors_, &QTreeWidget::currentItemChanged, this,
          &LoadFileDialog::update);
  // The processor the bytes name, where a structure at their start says the
  // code runs, and where the code's instructions start when not on a word.
  for (const auto &value : rows_) {
    const auto binaryRow = value.toObject();
    if (binaryRow.value("loader").toString() != QLatin1String("binary"))
      continue;
    detectedProcessor_ = binaryRow.value("detected").toString();
    const auto print = binaryRow.value("fingerprint").toObject();
    if (!print.isEmpty()) {
      base_->setText(print.value("base").toString());
      entry_->setText(print.value("entry").toString());
    } else if (const int start = binaryRow.value("code_offset").toInt();
               start > 0) {
      offset_->setText(QStringLiteral("0x%1").arg(start, 0, 16));
    }
  }
  // Populate the raw placement first. A manually selected architecture or
  // a match on the filename alone must never become the default.
  // A universal Mach-O file lists every slice; the preferred one is the
  // host's own, which loading reads when no slice is named.
  int fallback = -1;
  for (int index = 0; index < loaders_->count(); ++index) {
    const auto row = rows_[index].toObject();
    if (!(loaders_->item(index)->flags() & Qt::ItemIsEnabled) ||
        row.value("manual").toBool() || row.value("by_name").toBool())
      continue;
    if (fallback < 0)
      fallback = index;
    if (row.value("preferred").toBool()) {
      fallback = index;
      break;
    }
  }
  if (fallback >= 0)
    loaders_->setCurrentRow(fallback);
  select();
}

int LoadFileDialog::row() const {
  // Qt can give the first item keyboard focus without selecting it.
  // Focus alone must not accept a format suggested only by the file name.
  const auto *item = loaders_->selectedItems().value(0);
  return item && (item->flags() & Qt::ItemIsEnabled) ? loaders_->row(item) : -1;
}

bool LoadFileDialog::binary() const {
  const int chosen = row();
  return chosen >= 0 && rows_[chosen].toObject().value("loader").toString() ==
                            QLatin1String("binary");
}

QString LoadFileDialog::chosenProcessor() const {
  const auto *item = processors_->currentItem();
  return item && item->data(0, BinaryRole).toBool()
             ? item->data(0, Qt::UserRole).toString()
             : QString();
}

std::optional<quint64> LoadFileDialog::number(const QLineEdit *field,
                                              std::optional<quint64> empty) {
  QString text = field->text().trimmed();
  if (text.isEmpty())
    return empty;
  if (text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
    text = text.mid(2);
  bool ok = false;
  const quint64 value = text.toULongLong(&ok, 16);
  return ok ? std::optional<quint64>(value) : std::nullopt;
}

LoadOptions LoadFileDialog::options() const {
  LoadOptions options;
  options.debugInfo = debugInfo_->isChecked();
  options.analysis = analysis_->isChecked();
  // A row the file's name alone suggests reads the file only when chosen,
  // as a binary file does.
  if (const int chosen = row(); chosen >= 0) {
    const auto picked = rows_[chosen].toObject();
    if (picked.value("loader").toString() == QLatin1String("plugin")) {
      options.loader = QStringLiteral("plugin");
      options.plugin = picked.value("plugin").toString();
      options.processor = picked.value("processor").toString();
      if (configuration_->isEnabled() &&
          !configuration_->text().trimmed().isEmpty())
        options.processor +=
            QLatin1Char(':') + configuration_->text().trimmed();
      options.offset = number(offset_, 0).value_or(0);
      options.entry = number(entry_);
      options.analysis = false;
      options.debugInfo = false;
    } else if (binary() || picked.value("by_name").toBool())
      options.loader = picked.value("loader").toString();
    // A static library's row reads the member it names, and a hybrid PE
    // image's row the view it names.
    if (picked.contains(QLatin1String("archive_member")))
      options.archiveMember = picked.value("archive_member");
    options.hybridView = picked.value("hybrid_view").toString();
    options.machoSlice = picked.value("macho_slice").toString();
  }
  if (binary()) {
    // The detected processor, kept, is the engine's to read again and
    // record as detected.
    options.processor =
        !detectedProcessor_.isEmpty() && chosenProcessor() == detectedProcessor_
            ? QStringLiteral("auto")
            : chosenProcessor();
    options.platform = platform_->currentData().toString();
    options.base = number(base_, 0).value_or(0);
    options.offset = number(offset_, 0).value_or(0);
    options.size = number(size_, 0).value_or(0);
    options.entry = number(entry_);
  }
  if (!armModes_->isHidden() &&
      (armModes_->isModified() || !armModes_->text().isEmpty()))
    options.armFunctionModes = parseArmModes(armModes_->text());
  return options;
}

bool LoadFileDialog::indicator() const { return indicator_->isChecked(); }

void LoadFileDialog::setIndicator(bool shown) { indicator_->setChecked(shown); }

void LoadFileDialog::setBinaryProcessor(const QString &processor) {
  binaryProcessor_ = processor;
  select();
}

void LoadFileDialog::setOptions(const QJsonObject &load, bool analysis,
                                bool debugInfo) {
  analysis_->setChecked(analysis);
  debugInfo_->setChecked(debugInfo);
  const auto modes = load.value("arm_function_modes").toObject();
  QStringList entries;
  for (auto it = modes.begin(); it != modes.end(); ++it)
    entries.append(it.key() + QLatin1Char(':') + it.value().toString());
  armModes_->setText(entries.join(QStringLiteral(", ")));
  const auto loader = load.value("loader").toString();
  if (loader == QLatin1String("plugin"))
    loaders_->setCurrentRow(-1);
  // The member of a static library the load read, by the key its row
  // names it by, or the view of a hybrid PE image, else the row of the
  // loader.
  const auto member = load.value("archive_member");
  const auto view = load.value("hybrid_view");
  const auto slice = load.value("macho_slice").toString();
  for (int index = 0; index < loaders_->count(); ++index) {
    const auto row = rows_[index].toObject();
    if ((loaders_->item(index)->flags() & Qt::ItemIsEnabled) &&
        (loader != QLatin1String("plugin") ||
         (row.value("plugin") == load.value("plugin") &&
          row.value("processor").toString() ==
              load.value("processor").toString().section(':', 0, 0))) &&
        (!member.isUndefined() ? row.value("archive_member") == member
         : !view.isUndefined() ? row.value("hybrid_view") == view
         : !slice.isEmpty()    ? row.value("macho_slice").toString() == slice
                               : row.value("loader").toString() == loader)) {
      loaders_->setCurrentRow(index);
      break;
    }
  }
  const auto chosen = [&](const char *source) {
    return load.value(QLatin1String(source)).toString() ==
           QLatin1String("chosen");
  };
  // A processor the user chose beats the one the bytes name; a detected
  // one is read again.
  if (chosen("processor_source")) {
    detectedProcessor_.clear();
    binaryProcessor_ = load.value("processor").toString();
  }
  base_->setText(load.value("base").toString(base_->text()));
  offset_->setText(load.value("offset").toString(offset_->text()));
  const auto size = load.value("size").toString();
  size_->setText(size == QLatin1String("0x0") ? QString() : size);
  entry_->setText(load.value("entry").toString());
  if (loader == QLatin1String("plugin"))
    configuration_->setText(load.value("processor").toString().section(':', 1));
  const int platform = platform_->findData(
      chosen("platform_source") ? load.value("platform").toString()
                                : QString());
  if (platform >= 0)
    platform_->setCurrentIndex(platform);
  select();
}

void LoadFileDialog::select() {
  const int chosen = row();
  const bool raw = binary();
  const QString plugin =
      chosen >= 0 ? rows_[chosen].toObject().value("plugin").toString()
                  : QString();
  const bool registered = !plugin.isEmpty();
  if (pluginPlacement_ != registered) {
    const QSignalBlocker offsetQuiet(offset_), entryQuiet(entry_);
    const QString offset = offset_->text(), entry = entry_->text();
    offset_->setText(alternateOffset_);
    entry_->setText(alternateEntry_);
    alternateOffset_ = offset;
    alternateEntry_ = entry;
    pluginPlacement_ = registered;
  }
  // A header names the processor; a binary file's is the user's to pick.
  const bool changingMode = processors_->isVisible() != raw;
  processors_->setEnabled(raw);
  processors_->setToolTip(
      registered ? rows_[chosen].toObject().value("description").toString()
      : raw      ? tr("Choose the processor the file's code runs on")
                 : tr("The file's header states the processor"));
  for (auto *field : {base_, size_}) {
    field->setEnabled(raw);
    placement_->setRowVisible(field, raw);
  }
  for (auto *field : {offset_, entry_}) {
    field->setEnabled(raw || registered);
    placement_->setRowVisible(field, raw || registered);
  }
  entry_->setPlaceholderText(registered ? tr("Processor default")
                                        : tr("The image base"));
  const auto syntax =
      registered ? rows_[chosen].toObject().value("configuration").toString()
                 : QString();
  if (configuration_->placeholderText() != syntax)
    configuration_->clear();
  configuration_->setPlaceholderText(syntax);
  configuration_->setToolTip(syntax);
  configuration_->setEnabled(!syntax.isEmpty());
  placement_->setRowVisible(configuration_, !syntax.isEmpty());
  debugInfo_->setEnabled(!registered);
  analysis_->setEnabled(!registered);
  platform_->setEnabled(raw);
  placement_->setRowVisible(platform_, raw);
  // What the bytes name beats what the user picked for another file.
  const QString wanted =
      raw ? (detectedProcessor_.isEmpty() ? binaryProcessor_
                                          : detectedProcessor_)
          : (chosen >= 0
                 ? rows_[chosen].toObject().value("processor").toString()
                 : QString());
  const bool armImage = !raw && !registered && wanted == QLatin1String("arm");
  placement_->setRowVisible(armModes_, armImage);
  // Reserve one line only for formats with live validation. Measure
  // the translated caption: a fallback face can be taller than the
  // empty label's font, enough to move OK as the user types.
  const bool editable = armImage || raw || registered;
  const auto *caption =
      placement_->labelForField(armImage ? armModes_ : offset_);
  note_->setMinimumHeight(editable ? caption->sizeHint().height() : 0);
  auto feedback = note_->sizePolicy();
  feedback.setRetainSizeWhenHidden(editable);
  note_->setSizePolicy(feedback);
  // Rewriting the tree moves its current item; the OK state follows once,
  // from the finished tree.
  const QSignalBlocker quiet(processors_);
  processors_->clearSelection();
  processors_->setCurrentItem(nullptr);
  for (int family = 0; family < processors_->topLevelItemCount(); ++family) {
    auto *folder = processors_->topLevelItem(family);
    for (int child = 0; child < folder->childCount(); ++child) {
      auto *item = folder->child(child);
      const bool usable = !raw || item->data(0, BinaryRole).toBool();
      item->setFlags(usable ? item->flags() | Qt::ItemIsEnabled
                            : item->flags() & ~Qt::ItemIsEnabled);
      if (!wanted.isEmpty() && item->data(0, PluginRole).toString() == plugin &&
          item->data(0, Qt::UserRole).toString() == wanted) {
        processors_->setCurrentItem(item);
        item->setSelected(true);
        processors_->scrollToItem(item);
      }
    }
  }
  // Reuse the same translated description and short name as the tree.
  // Unlisted processors are already explained by the note below.
  const auto *current = processors_->currentItem();
  processors_->setVisible(raw);
  if (raw && !current)
    processors_->scrollToTop();
  processorHeading_->setVisible(raw);
  placement_->setRowVisible(processorSummary_, !raw && current);
  if (!raw && current) {
    processorSummary_->setText(current->text(0) + QStringLiteral(" · ") +
                               current->text(1));
    processorSummary_->setToolTip(processors_->toolTip());
  }
  update();

  // Keep the user's width and the format list in place when possible. On a
  // small display the expanded dialog may need to move up to keep OK in reach.
  if (isVisible() && changingMode && !isMaximized()) {
    // Release the previous form's height before resizing. WrappingDialog
    // then fits any extra lines of feedback without squeezing the options.
    layout()->activate();
    setMinimumHeight(layout()->totalMinimumSize().height());
    const auto room = screen()->availableGeometry();
    const auto wanted = fitToScreen(sizeHint(), room.size());
    resize(width(), wanted.height());
    if (frameGeometry().bottom() > room.bottom())
      move(x(),
           std::max(room.top(), room.bottom() - frameGeometry().height() + 1));
  }
}

QString LoadFileDialog::identification() const {
  const int chosen = row();
  if (chosen < 0)
    return {};
  const auto binaryRow = rows_[chosen].toObject();
  if (!binaryRow.contains("guesses"))
    return {};
  const auto evidence = binaryRow.value("evidence").toString();
  const auto print = binaryRow.value("fingerprint").toObject();
  if (!print.isEmpty())
    return tr("Read from the bytes: %1, entry %2, base %3")
        .arg(evidence, print.value("entry").toString(),
             print.value("base").toString());
  if (!binaryRow.value("detected").toString().isEmpty())
    return tr("Read from the bytes: %1").arg(evidence);
  const auto status = binaryRow.value("status").toString();
  const auto guesses = binaryRow.value("guesses").toArray();
  const auto name = [&](int index) {
    return guesses.at(index).toObject().value("name").toString();
  };
  if (guesses.isEmpty())
    return tr("No part of the file looks like code of an instruction set "
              "NeverD knows; choose the processor its code runs on");
  if (status == QLatin1String("width_unclear") && guesses.size() > 1)
    return tr("The code looks like %1 or %2, and its instructions do not "
              "tell which; choose the processor its code runs on")
        .arg(name(0), name(1));
  if (status == QLatin1String("settled"))
    return tr("The code looks like %1, which NeverD cannot decode; choose a "
              "processor to read it as one anyway")
        .arg(name(0));
  return tr("The code looks most like %1, but not clearly; choose the "
            "processor its code runs on")
      .arg(name(0));
}

void LoadFileDialog::update() {
  QString note;
  QLineEdit *invalid = nullptr;
  bool unavailable = false;
  bool acceptable = false;
  const int chosen = row();
  if (chosen < 0) {
    bool onlyNames = true;
    unavailable = true;
    for (const auto &value : rows_) {
      const auto format = value.toObject();
      if (!format.value("loadable").toBool())
        continue;
      unavailable = false;
      if (!format.value("by_name").toBool()) {
        onlyNames = false;
        break;
      }
    }
    if (unavailable) {
      const auto first = rows_.isEmpty() ? QJsonObject() : rows_[0].toObject();
      note = tr("NeverD cannot load this file: %1")
                 .arg(first.value("reason").toString());
    } else if (onlyNames) {
      note = tr("Only the file's name suggests a format; choose a row "
                "to load the file that way");
    } else {
      note = tr("Choose a format to load this file.");
    }
  } else if (rows_[chosen].toObject().value("loader").toString() ==
             QLatin1String("plugin")) {
    if (!number(offset_, 0))
      invalid = offset_;
    else if (!entry_->text().trimmed().isEmpty() && !number(entry_))
      invalid = entry_;
    else {
      acceptable = true;
      note = rows_[chosen].toObject().value("lift").toBool()
                 ? tr("Processor plugin: open the graph with Space and "
                      "pseudocode with F5.")
             : rows_[chosen].toObject().value("graph_only").toBool()
                 ? tr("Open the control flow graph with Space. Pseudocode is "
                      "unavailable.")
                 : tr("This processor provides disassembly only, without a "
                      "graph or pseudocode.");
    }
  } else if (binary()) {
    const QString identified = identification();
    if (chosenProcessor().isEmpty())
      note = identified.isEmpty()
                 ? tr("Choose the processor the file's code runs on")
                 : identified;
    else if (!number(base_, 0))
      invalid = base_;
    else if (!number(offset_, 0))
      invalid = offset_;
    else if (!number(size_, 0))
      invalid = size_;
    else if (!entry_->text().trimmed().isEmpty() && !number(entry_))
      invalid = entry_;
    else {
      acceptable = true;
      note = identified;
    }
  } else {
    acceptable = rows_[chosen].toObject().value("loadable").toBool();
    // A processor the list does not name still shows.
    const auto processor =
        rows_[chosen].toObject().value("processor").toString();
    if (!processor.isEmpty() && !processors_->currentItem())
      note = tr("Processor: %1").arg(processor);
  }
  if (!armModes_->isHidden() && !parseArmModes(armModes_->text())) {
    invalid = armModes_;
    note = tr("Enter each hexadecimal function address once, followed by :arm "
              "or :thumb. Separate entries with commas.");
    acceptable = false;
  }
  ok_->setEnabled(acceptable);
  showNote(note, invalid, unavailable);
}

void LoadFileDialog::showNote(QString note, QLineEdit *invalid,
                              bool unavailable) {
  // A format change can hide an invalid field without changing its text.
  // The marker belongs to the field blocking this load, not to that draft.
  const auto label = [this](QLineEdit *field) {
    return static_cast<QLabel *>(placement_->labelForField(field));
  };
  if (invalidField_ && invalidField_ != invalid) {
    setStatusTone(*label(invalidField_), {});
    invalidField_->setAccessibleDescription({});
  }
  invalidField_ = invalid;
  if (invalid) {
    auto *caption = label(invalid);
    setStatusTone(*caption, QStringLiteral("error"));
    if (invalid == armModes_)
      invalid->setAccessibleDescription(note);
    else {
      // Keep the reason readable even after pasting a long unbroken value.
      const auto message = tr("%1 is not a hexadecimal number");
      invalid->setAccessibleDescription(message.arg(invalid->text()));
      const auto value = note_->fontMetrics().elidedText(
          invalid->text(), Qt::ElideMiddle, invalid->sizeHint().width());
      note = withoutMnemonic(caption->text()) + QStringLiteral(" · ") +
             message.arg(value);
    }
  }
  const bool error = invalid || unavailable;
  // The field label and glyph already point at a typing error. Reserve
  // an emphasized message for a format with no field the user can fix.
  setStatusTone(*note_, unavailable ? QStringLiteral("error") : QString());
  if (!note.isEmpty())
    noteIcon_->setIcon(icon(error ? QStringLiteral("message_critical")
                                  : QStringLiteral("message_information")));
  noteIcon_->setVisible(!note.isEmpty());
  setStatusMessage(*note_, *noteIcon_, note);
  note_->setVisible(!note.isEmpty());
}

} // namespace neverd::gui
