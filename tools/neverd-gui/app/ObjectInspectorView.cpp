//===- ObjectInspectorView.cpp - Offline artifact inspector --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Present artifact fields, typed locations and bytes from a cancellable worker.
//
//===----------------------------------------------------------------------===//

#include "ObjectInspectorView.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "BidiText.h"
#include "DiagnosticText.h"
#include "ElidedLabel.h"
#include "EmptyState.h"
#include "FlowLayout.h"
#include "IconLabel.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "SecondaryTextDelegate.h"
#include "SingleLineText.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include "neverd/object/Limits.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPersistentModelIndex>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtEndian>
#include <algorithm>
#include <limits>
#include <utility>

namespace neverd::gui {
namespace {
constexpr int kPageRows = 100;
constexpr int kHexDisplayBytes = 256;
constexpr auto kObjectOperation = "object_inspect";

enum FieldColumn {
  kNameColumn,
  kValueColumn,
  kSizeColumn,
  kLocationColumn,
  kStateColumn,
  kColumnCount
};

// A PE data directory is one stored record but two independent DWORDs.
// Identify it by the worker's stable field ID, not by the visible row or by
// width alone (ImageBase, for example, can be a genuine 64-bit scalar).
constexpr qsizetype kDirectoryWordDigits = 2 * sizeof(quint32);
bool directoryEntry(const QJsonObject &Row) {
  return Row["id"].toString().startsWith(QLatin1String("pe.directory.")) &&
         Row["byte_order"] == "little" &&
         Row["bytes"].toString().size() == 2 * kDirectoryWordDigits;
}

QJsonObject location(const QJsonObject &Field, const char *Key,
                     const QString &Kind) {
  for (const auto &V : Field[Key].toArray()) {
    auto L = V.toObject();
    if (L["kind"] == Kind)
      return L;
  }
  return {};
}

QString coordinateLabel(const QString &Kind) {
  if (Kind == "file")
    return ObjectInspectorView::tr("File offset");
  if (Kind == "slice")
    return ObjectInspectorView::tr("Slice offset");
  if (Kind == "member")
    return ObjectInspectorView::tr("Member offset");
  if (Kind == "decoded")
    return ObjectInspectorView::tr("Decoded offset");
  if (Kind == "va" || Kind == "rva" || Kind == "vm" || Kind == "pc")
    return Kind.toUpper();
  return Kind;
}

enum class LocationText { Display, Raw };

QString formatRange(const QString &Kind, const QString &Start,
                    const QString &Size,
                    LocationText Form = LocationText::Display) {
  const auto Range = QStringLiteral("%1 (+%2)").arg(Start, Size);
  if (Form == LocationText::Raw)
    return Kind + QLatin1Char(' ') + Range;
  return coordinateLabel(Kind) + QLatin1Char(' ') + leftToRight(Range);
}

QString formatLocation(const QJsonObject &Loc,
                       LocationText Form = LocationText::Display) {
  if (Loc.isEmpty())
    return {};
  auto Text = formatRange(Loc["kind"].toString(), Loc["start"].toString(),
                          Loc["size"].toString(), Form);
  if (const auto Source = Loc["source"].toString(); !Source.isEmpty())
    Text += QStringLiteral(" · ") + Source;
  return Text;
}

quint64 editWidth(const QJsonObject &Row) {
  if (!Row["editable"].toBool() && !Row["copy_edit"].isObject())
    return 0;
  const auto Size = location(Row, "encoding", QStringLiteral("file"))["size"]
                        .toString()
                        .toULongLong(nullptr, 0);
  return Size <= ::neverd::object::limits::kMaxFieldBytes ? Size : 0;
}

// Formatting a value belongs to the view. The worker still decides which
// fields are writable and rechecks the original bytes before saving a copy.
enum class ValueForm { Text, Hex, Number, Little, Big, Version };

ValueForm valueForm(const QJsonObject &Row, const QString &Hex) {
  const auto Format = Row["evidence"].toObject()["edit_format"].toString();
  if (Format == "uint16")
    return ValueForm::Number;
  if (Format == "version")
    return ValueForm::Version;
  const auto Copy = Row["copy_edit"].toObject()["format"].toString();
  if (Copy == "uint")
    return Row["byte_order"] == "big" ? ValueForm::Big : ValueForm::Little;
  if (Copy == "record")
    return ValueForm::Hex;
  const auto Bytes = QByteArray::fromHex(Hex.toLatin1());
  return std::all_of(Bytes.cbegin(), Bytes.cend(),
                     [](char C) { return C >= ' ' && C <= '~'; })
             ? ValueForm::Text
             : ValueForm::Hex;
}

QString formatValue(ValueForm Form, const QString &Hex) {
  const auto Bytes = QByteArray::fromHex(Hex.toLatin1());
  switch (Form) {
  case ValueForm::Text:
    return QString::fromLatin1(Bytes);
  case ValueForm::Hex:
    return QString::fromLatin1(Bytes.toHex(' '));
  case ValueForm::Number:
  case ValueForm::Little:
  case ValueForm::Big: {
    quint64 Value = 0;
    for (qsizetype I = 0; I < Bytes.size(); ++I) {
      const auto Index = Form == ValueForm::Big ? I : Bytes.size() - 1 - I;
      Value = (Value << 8) | static_cast<quint8>(Bytes.at(Index));
    }
    return Form == ValueForm::Number
               ? QString::number(Value)
               : QStringLiteral("0x") + QString::number(Value, 16);
  }
  case ValueForm::Version: {
    // Each PE version DWORD holds the earlier component in the high word.
    QStringList Parts;
    for (int Offset : {2, 0, 6, 4})
      Parts << QString::number(
          qFromLittleEndian<quint16>(Bytes.constData() + Offset));
    return Parts.join(QLatin1Char('.'));
  }
  }
  Q_UNREACHABLE();
}

quint64 maximumValue(qsizetype Width) {
  Q_ASSERT(Width > 0 && Width <= qsizetype(sizeof(quint64)));
  return std::numeric_limits<quint64>::max() >> ((sizeof(quint64) - Width) * 8);
}

QString valueHint(ValueForm Form, qsizetype Width) {
  switch (Form) {
  case ValueForm::Text:
    return ObjectInspectorView::tr("Enter %1 printable ASCII characters.")
        .arg(Width);
  case ValueForm::Hex:
    return ObjectInspectorView::tr("Enter %1 hexadecimal byte pairs.")
        .arg(Width);
  case ValueForm::Number:
  case ValueForm::Little:
  case ValueForm::Big:
    return ObjectInspectorView::tr(
               "Enter 0 to %1 in decimal or hexadecimal (0x…).")
        .arg(maximumValue(Width));
  case ValueForm::Version:
    return ObjectInspectorView::tr(
        "Use four numbers from 0 to 65535, e.g. 1.0.0.0.");
  }
  Q_UNREACHABLE();
}

QString encodeValue(ValueForm Form, QString Text, qsizetype Width) {
  switch (Form) {
  case ValueForm::Hex:
    Text.remove(QLatin1Char(' '));
    if (Text.size() != Width * 2 ||
        !std::all_of(Text.cbegin(), Text.cend(), [](QChar C) {
          return (C >= '0' && C <= '9') || (C >= 'a' && C <= 'f') ||
                 (C >= 'A' && C <= 'F');
        }))
      return {};
    return Text.toLower();
  case ValueForm::Text:
    if (Text.size() != Width ||
        !std::all_of(Text.cbegin(), Text.cend(),
                     [](QChar C) { return C >= ' ' && C <= '~'; }))
      return {};
    return QString::fromLatin1(Text.toLatin1().toHex());
  case ValueForm::Number:
  case ValueForm::Little:
  case ValueForm::Big: {
    Text = Text.trimmed();
    const bool Hex = Text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive);
    bool OK = false;
    auto Value = Text.toULongLong(&OK, Hex ? 16 : 10);
    if (!OK || Value > maximumValue(Width))
      return {};
    QByteArray Bytes(Width, Qt::Uninitialized);
    for (qsizetype I = 0; I < Width; ++I) {
      Bytes[Form == ValueForm::Big ? Width - 1 - I : I] =
          static_cast<char>(Value & 0xff);
      Value >>= 8;
    }
    return QString::fromLatin1(Bytes.toHex());
  }
  case ValueForm::Version: {
    const auto Parts = Text.trimmed().split(QLatin1Char('.'));
    if (Parts.size() != 4)
      return {};
    QByteArray Bytes(8, Qt::Uninitialized);
    for (int I = 0; I < Parts.size(); ++I) {
      bool OK = false;
      const auto Word = Parts.at(I).toUShort(&OK);
      if (!OK)
        return {};
      qToLittleEndian<quint16>(Word, Bytes.data() + 2 * (I ^ 1));
    }
    return QString::fromLatin1(Bytes.toHex());
  }
  }
  Q_UNREACHABLE();
}

// Translate the worker's fixed table titles, never the artifact's field
// names. A table ID is not a title: "segments" is "Program Headers" in
// an ELF report but "Segments" in a Mach-O report.
QString tableTitle(const QString &Name) {
  static constexpr const char *Titles[] = {
      QT_TRANSLATE_NOOP("ObjectStructure", "Accelerators"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Audio Channels"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Bundle Storage Regions"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Bytecode Regions"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Cache Mappings"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Cached Images"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Classes"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Code Ranges"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Components"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Data Directories"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Declared Mapping"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Dialogs"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Dynamic Entries"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Dynamic Libraries"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Entries"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Exports"),
      QT_TRANSLATE_NOOP("ObjectStructure", "File Overlay"),
      QT_TRANSLATE_NOOP("ObjectStructure", "File Set Images"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Files"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Findings"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Headers"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Hybrid Code"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Imports"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Instructions"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Keybags"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Load Commands"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Local Annotations"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Local Artifacts"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Manifest"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Manifests"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Members"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Menus"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Message Tables"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Metadata"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Metadata Trailers"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Notes"),
      QT_TRANSLATE_NOOP("ObjectStructure", "ONNX Graphs"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Packages"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Parameters"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Payload"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Pictures"),
      QT_TRANSLATE_NOOP("ObjectStructure", "PlayStation Media"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Program Headers"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Relocations"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Resources"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Restore Info"),
      QT_TRANSLATE_NOOP("ObjectStructure", "SBF Instructions"),
      QT_TRANSLATE_NOOP("ObjectStructure", "SBF Loader Relocations"),
      QT_TRANSLATE_NOOP("ObjectStructure", "SBF VM Regions"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Section Headers"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Sections"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Segments"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Selected Image Sections"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Selected Image Segments"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Sounds"),
      QT_TRANSLATE_NOOP("ObjectStructure", "String Tables"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Structure Records"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Symbols"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Tensors"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Universal Slices"),
      QT_TRANSLATE_NOOP("ObjectStructure", "User Metadata"),
      QT_TRANSLATE_NOOP("ObjectStructure", "Version Information"),
  };
  for (const auto *Title : Titles)
    if (Name == QLatin1StringView(Title))
      return QCoreApplication::translate("ObjectStructure", Title);
  return Name;
}

QString describeStatus(const QString &State) {
  if (State == "memory_only")
    return QObject::tr("Memory only");
  if (State == "unmapped")
    return QObject::tr("Unmapped");
  if (State == "ambiguous")
    return QObject::tr("Ambiguous mapping");
  if (State == "absent")
    return QObject::tr("Absent");
  if (State == "truncated")
    return QObject::tr("Truncated");
  if (State == "malformed")
    return QObject::tr("Malformed");
  if (State == "unsupported_encoding")
    return QObject::tr("Unsupported encoding");
  if (State == "external")
    return ObjectInspectorView::tr("External");
  if (State == "directory")
    return ObjectInspectorView::tr("Directory");
  if (State == "link")
    return ObjectInspectorView::tr("Link");
  if (State == "damaged")
    return ObjectInspectorView::tr("Damaged");
  return State;
}

// Copy a bare number, not its translated coordinate label or bidi marks.
QString copyValue(const QTableWidgetItem &Cell) {
  const auto Plain = Cell.data(Qt::UserRole);
  return Plain.isValid() ? Plain.toString() : Cell.text();
}

// Keep type and location quieter than the value. Recolor indicators without
// replacing a live editor on a theme change.
void styleFieldLabels(QTableWidget &Fields, int Index) {
  const auto &Colors = Theme::instance();
  const auto Secondary = Colors.chrome("SecondaryText");
  Fields.item(Index, kLocationColumn)->setForeground(Secondary);
  auto *State = Fields.item(Index, kStateColumn);
  if (State->data(Qt::UserRole).toBool())
    State->setForeground(Colors.color(ColorRole::DiffChanged));
  else
    State->setForeground(Secondary);
}

// Tag only rows we create from actual byte changes, never decoded field
// names. Reapply their ink without moving the reader or
// recreating a report when the user switches theme.
void styleChangeBytes(QPlainTextEdit *View) {
  const auto &Colors = Theme::instance();
  QTextCursor Span(View->document());
  Span.beginEditBlock();
  const auto Font = codeColumnFont();
  for (auto Row = View->document()->begin(); Row.isValid(); Row = Row.next()) {
    const int Role = Row.userState();
    if (Role != int(ColorRole::DiffAdded) &&
        Role != int(ColorRole::DiffRemoved))
      continue;
    Span.setPosition(Row.position());
    Span.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    QTextCharFormat Format;
    Format.setFont(Font);
    Format.setForeground(Colors.color(static_cast<ColorRole>(Role)));
    Span.setCharFormat(Format);
  }
  Span.endEditBlock();
}

// Filter just the displayed level. Hiding an ancestor would also hide
// matching entries below it, and recursive filtering would walk subfolders.
class FolderMatches final : public QSortFilterProxyModel {
public:
  void setFolder(const QModelIndex &Index) {
    beginFilterChange();
    Root = Index;
    endFilterChange(Direction::Rows);
  }

  bool isFolder(const QModelIndex &Index) const {
    return Root.isValid() && Root == mapToSource(Index);
  }

  QVariant headerData(int Section, Qt::Orientation Orientation,
                      int Role) const override {
    if (Orientation == Qt::Horizontal && Role == Qt::DisplayRole) {
      if (Section == 0)
        return ObjectInspectorView::tr("Name");
      if (Section == 1)
        return ObjectInspectorView::tr("Size");
      if (Section == 3)
        return ObjectInspectorView::tr("Modified");
    }
    return QSortFilterProxyModel::headerData(Section, Orientation, Role);
  }

  QVariant data(const QModelIndex &Index, int Role) const override {
    // Don't run the last digit of the size into the first digit of the date.
    if (Index.column() == 1 && Role == Qt::TextAlignmentRole)
      return int(Qt::AlignLeading | Qt::AlignVCenter);
    if (Role == Qt::ToolTipRole)
      return Qt::convertFromPlainText(QDir::toNativeSeparators(
          Index.data(QFileSystemModel::FilePathRole).toString()));
    return QSortFilterProxyModel::data(Index, Role);
  }

private:
  bool filterAcceptsRow(int Row, const QModelIndex &Parent) const override {
    return Root.isValid() &&
           (Root != Parent ||
            QSortFilterProxyModel::filterAcceptsRow(Row, Parent));
  }

  QPersistentModelIndex Root;
};
} // namespace

struct ObjectInspectorView::FolderPage final : QWidget {
  explicit FolderPage(ObjectInspectorView &Owner) : QWidget(&Owner) {
    auto *Layout = new QVBoxLayout(this);
    Layout->setContentsMargins(0, 0, 0, 0);
    auto *Search = new QHBoxLayout;
    Filter = makeFilterEdit(this);
    Filter->setObjectName(QStringLiteral("objectFolderFilter"));
    Filter->setPlaceholderText(
        ObjectInspectorView::tr("Filter files and folders"));
    Filter->setAccessibleName(Filter->placeholderText());
    Search->addWidget(Filter, 1);
    auto *Options = makeRowTool(this, toolIcon(QStringLiteral("options")));
    Options->setObjectName(QStringLiteral("objectFolderOptions"));
    Options->setToolTip(ObjectInspectorView::tr("Input options…"));
    Options->setAccessibleName(Options->toolTip());
    connect(Options, &QToolButton::clicked, &Owner,
            &ObjectInspectorView::changeOptions);
    Search->addWidget(Options);
    Layout->addLayout(Search);

    Files.setReadOnly(true);
    Files.setOption(QFileSystemModel::DontResolveSymlinks);
    Files.setFilter(QDir::AllDirs | QDir::AllEntries | QDir::NoDotAndDotDot |
                    QDir::NoSymLinks);
    Files.setIconProvider(fileIcons());
    Matches.setSourceModel(&Files);
    Matches.setFilterCaseSensitivity(Qt::CaseInsensitive);
    Entries = new QTreeView(this);
    Entries->setObjectName(QStringLiteral("objectFolderEntries"));
    Entries->setModel(&Matches);
    Entries->setRootIsDecorated(false);
    Entries->setItemsExpandable(false);
    Entries->setExpandsOnDoubleClick(false);
    Entries->setUniformRowHeights(true);
    Entries->setEditTriggers(QAbstractItemView::NoEditTriggers);
    Entries->setTextElideMode(Qt::ElideMiddle);
    Entries->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    Entries->hideColumn(2); // Keep name, size and modification date.
    auto *Header = Entries->header();
    Header->setStretchLastSection(false);
    Header->setMinimumSectionSize(Header->defaultSectionSize());
    Header->setSectionResizeMode(0, QHeaderView::Stretch);
    Header->setResizeContentsPrecision(0); // Only measure visible rows.
    Header->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    Header->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    connect(Header, &QHeaderView::geometriesChanged, this, [this] {
      namespace config = ::neverd::limits::gui_config;
      const int Name =
          config::kWorkbenchStyleFileNameDigits *
              Entries->fontMetrics().horizontalAdvance(QLatin1Char('0')) +
          config::kWorkbenchStyleSmallIconSize;
      const int Room = Entries->viewport()->width() - Entries->columnWidth(1);
      Entries->setColumnHidden(
          3, Room < Name + config::kWorkbenchStyleFileColumnMaximumWidth);
    });
    Layout->addWidget(Entries, 1);
    Hint = emptyStateLabel(*Entries, {}, rowIcon(QStringLiteral("folder")));
    Hint->setObjectName(QStringLiteral("objectFolderHint"));
    Help = new QLabel(this);
    Help->setObjectName(QStringLiteral("objectFolderStatus"));
    Help->setProperty("statusLine", true);
    Help->setWordWrap(true);
    Layout->addWidget(Help);

    activateOnReturn(*Entries);
    navigateFromFilter(*Filter, *Entries);
    connect(Filter, &QLineEdit::textChanged, this, [this](const QString &Text) {
      Matches.setFilterFixedString(Text);
      refresh();
    });
    connect(&Matches, &QAbstractItemModel::rowsInserted, this,
            &FolderPage::refresh);
    connect(&Matches, &QAbstractItemModel::rowsRemoved, this,
            &FolderPage::refresh);
    connect(&Matches, &QAbstractItemModel::modelReset, this,
            &FolderPage::refresh);
    connect(&Files, &QFileSystemModel::directoryLoaded, this,
            &FolderPage::refresh);
    const auto Open = [this, &Owner](const QModelIndex &Index) {
      if (!Entries->isVisible() || !Matches.isFolder(Index.parent()))
        return;
      const auto Source = Matches.mapToSource(Index.siblingAtColumn(0));
      // Check the selected entry again: its type may have changed since
      // QFileSystemModel populated this folder.
      const QFileInfo Entry(Files.filePath(Source));
      if (Entry.isSymLink() || Entry.isJunction() ||
          (!Entry.isFile() && !Entry.isDir()))
        return;
      History.append(Visit{Owner.Input, Filter->text(), Source});
      Owner.openInput(Entry.absoluteFilePath());
    };
    connect(Entries, &QTreeView::activated, this, Open);
    connect(Filter, &QLineEdit::returnPressed, this,
            [this, Open] { Open(Entries->currentIndex()); });
  }

  void showFolder(const QString &Path) {
    // Remove the old query before mapping a new root, then restore the
    // destination's own query on Back. An invalid root means "Computer"
    // to a Qt file view; never substitute it for a missing folder.
    Filter->clear();
    const QFileInfo Info(Path);
    QModelIndex Root;
    if (!Info.isSymLink() && !Info.isJunction() && Info.isDir())
      Root = Files.setRootPath(Info.absoluteFilePath());
    if (Root.isValid() && QFileInfo(Files.rootPath()) != Info)
      Root = {};
    Matches.setFolder(Root);
    Entries->setRootIndex(Matches.mapFromSource(Root));
    refresh();
  }

  void back(ObjectInspectorView &Owner) {
    const auto Previous = History.takeLast();
    Owner.openInput(Previous.Path, /*BackToFolder=*/true);
    Filter->setText(Previous.Query);
    if (const auto Selected = Matches.mapFromSource(Previous.Entry);
        Matches.isFolder(Selected.parent()))
      Entries->setCurrentIndex(Selected);
  }

  void refresh() {
    const auto Root = Entries->rootIndex();
    const bool Available =
        Matches.isFolder(Root) && QFileInfo(Files.rootPath()).isDir();
    Entries->setVisible(Available);
    if (!Available) {
      Help->setText(ObjectInspectorView::tr("Folder unavailable"));
      return;
    }
    const auto First = Matches.index(0, 0, Root);
    Help->setText(First.isValid() ? ObjectInspectorView::tr(
                                        "Double-click or press Enter to open")
                                  : QString());
    Hint->setText(
        Filter->text().isEmpty()
            ? ObjectInspectorView::tr("No files or folders")
            : ObjectInspectorView::tr("No matching files or folders"));
    Hint->setVisible(!First.isValid());
    if (Entries->currentIndex().parent() != Root)
      Entries->setCurrentIndex(First);
  }

  struct Visit {
    QString Path, Query;
    QPersistentModelIndex Entry;
  };
  QVector<Visit> History;
  QFileSystemModel Files;
  FolderMatches Matches;
  QLineEdit *Filter;
  QTreeView *Entries;
  QLabel *Hint, *Help;
};

// Let the table own the editor, including scrolling, focus and Escape.
// Never put an unchecked display string into the item model.
struct ObjectInspectorView::ValueDelegate final : QStyledItemDelegate {
  explicit ValueDelegate(ObjectInspectorView &View)
      : QStyledItemDelegate(View.Table), View(View) {}

  struct Editor final : QLineEdit {
    Editor(QWidget *Parent, ValueForm Form, qsizetype Width, bool Annotation)
        : QLineEdit(Parent), Form(Form), Width(Width), Annotation(Annotation) {}

    void keyPressEvent(QKeyEvent *Key) override {
      QLineEdit::keyPressEvent(Key);
      // The delegate already queued this commit. Don't let Return propagate
      // to the table's activation handler and reopen the same cell.
      if (Key->key() == Qt::Key_Return || Key->key() == Qt::Key_Enter)
        Key->accept();
    }

    QString bytes() const {
      if (Annotation && (text().contains('"') || text().contains('\\')))
        return {};
      return encodeValue(Form, text(), Width);
    }

    const ValueForm Form;
    const qsizetype Width;
    const bool Annotation;
    // Only the selected word of a directory entry is exposed to the editor.
    // The worker still receives the complete record as one undoable change.
    qsizetype WordOffset = -1;
    QString PreviousStatus;
  };

  QWidget *createEditor(QWidget *Parent, const QStyleOptionViewItem &,
                        const QModelIndex &Index) const override {
    const auto Row =
        Index.siblingAtColumn(kNameColumn).data(Qt::UserRole).toJsonObject();
    const auto Width = editWidth(Row);
    const auto Current =
        View.changeFor(Row)["new_bytes"].toString(Row["bytes"].toString());
    if (!Width || Current.size() != qsizetype(Width * 2))
      return nullptr;
    const bool Word = !View.EditAsBytes && directoryEntry(Row);
    const auto Form = Word               ? ValueForm::Little
                      : View.EditAsBytes ? ValueForm::Hex
                                         : valueForm(Row, Current);
    auto *Value = new Editor(Parent, Form, Word ? sizeof(quint32) : Width,
                             Row["id"] == "evm.annotation.label");
    Value->PreviousStatus = View.Status->text();
    Value->setObjectName(QStringLiteral("objectValueEditor"));
    auto Label = Row["name"].toString();
    if (Word) {
      Value->WordOffset =
          Index.column() == kSizeColumn ? kDirectoryWordDigits : 0;
      Label += QStringLiteral(" · ") +
               View.Table->horizontalHeaderItem(Index.column())->text();
    }
    Value->setAccessibleName(Label);
    Value->setLayoutDirection(Qt::LeftToRight);
    Value->setFrame(false);
    Value->setAutoFillBackground(true);
    Value->setFont(codeColumnFont());
    const auto Hint = valueHint(Form, Value->Width);
    Value->setToolTip(Hint);
    Value->setAccessibleDescription(Hint);
    // Use the edit-colored tick, not the white glyph for a filled checkbox.
    auto *Accept =
        Value->addAction(icon("copied"), QLineEdit::TrailingPosition);
    Accept->setText(ObjectInspectorView::tr("Apply value"));
    connect(Accept, &QAction::triggered, Value,
            [this] { View.Table->setFocus(Qt::OtherFocusReason); });
    connect(Value, &QLineEdit::textChanged, Value, [this, Value, Accept, Hint] {
      const bool Valid = !Value->bytes().isEmpty();
      Accept->setEnabled(Valid);
      View.Status->setText(
          !Valid && Value->Annotation
              ? ObjectInspectorView::tr(
                    "Use printable ASCII without quotes or backslashes.")
              : Hint);
    });
    return Value;
  }

  void setEditorData(QWidget *Widget, const QModelIndex &Index) const override {
    auto *Value = static_cast<Editor *>(Widget);
    const auto Row =
        Index.siblingAtColumn(kNameColumn).data(Qt::UserRole).toJsonObject();
    auto Bytes =
        View.changeFor(Row)["new_bytes"].toString(Row["bytes"].toString());
    if (Value->WordOffset >= 0)
      Bytes = Bytes.mid(Value->WordOffset, kDirectoryWordDigits);
    Value->setText(formatValue(Value->Form, Bytes));
    Value->selectAll();
  }

  void setModelData(QWidget *Widget, QAbstractItemModel *,
                    const QModelIndex &Index) const override {
    const auto *Value = static_cast<Editor *>(Widget);
    View.Status->setText(Value->PreviousStatus);
    auto Bytes = Value->bytes();
    if (Bytes.isEmpty())
      return;
    const auto Row =
        Index.siblingAtColumn(kNameColumn).data(Qt::UserRole).toJsonObject();
    if (Value->WordOffset >= 0) {
      auto Record =
          View.changeFor(Row)["new_bytes"].toString(Row["bytes"].toString());
      Record.replace(Value->WordOffset, kDirectoryWordDigits, Bytes);
      Bytes = std::move(Record);
    }
    View.commitValue(Row, Bytes);
  }

  bool eventFilter(QObject *Object, QEvent *Event) override {
    if (Event->type() == QEvent::KeyPress) {
      const int Key = static_cast<QKeyEvent *>(Event)->key();
      if (Key == Qt::Key_Escape)
        View.Status->setText(static_cast<Editor *>(Object)->PreviousStatus);
      if (Key == Qt::Key_Return || Key == Qt::Key_Enter || Key == Qt::Key_Tab ||
          Key == Qt::Key_Backtab) {
        auto *Value = static_cast<Editor *>(Object);
        if (Value->bytes().isEmpty()) {
          Value->selectAll();
          return true;
        }
      }
    }
    return QStyledItemDelegate::eventFilter(Object, Event);
  }

  ObjectInspectorView &View;
};

ObjectInspectorView::ObjectInspectorView(const QString &Worker, QWidget *Parent,
                                         ActionRegistry *Registry)
    : QWidget(Parent) {
  setObjectName(QStringLiteral("objectInspector"));
  auto *Layout = new QVBoxLayout(this);
  Summary = new ElidedLabel(this);
  Summary->setObjectName(QStringLiteral("objectSummary"));
  Summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
  if (Registry) {
    setAcceptDrops(true);
    Layout->setContentsMargins(
        ::neverd::limits::gui_config::kChooserViewCommandRowMargins);
    InputBar = new QHBoxLayout;
    auto TitleFont = font();
    TitleFont.setWeight(QFont::DemiBold);
    EmptyHint = new EmptyStateLabel(
        tr("Open a file in the workbench to see its structure."),
        rowIcon(QStringLiteral("view_details")), this);
    EmptyHint->setObjectName(QStringLiteral("objectEmptyHint"));
    EmptyHint->setProperty("emptyState", true);
    EmptyHint->setAlignment(Qt::AlignCenter);
    EmptyHint->setWordWrap(true);
    EmptyHint->setAttribute(Qt::WA_TransparentForMouseEvents);
    Layout->addWidget(EmptyHint, 1);
    FolderBack = makeRowTool(this, icon(isRightToLeft() ? "forward" : "back"));
    FolderBack->setObjectName(QStringLiteral("objectFolderBack"));
    FolderBack->setToolTip(tr("Back to folder"));
    FolderBack->setAccessibleName(FolderBack->toolTip());
    connect(FolderBack, &QToolButton::clicked, this, [this] {
      if (!Folder || Folder->History.isEmpty())
        return;
      const auto Back = [this] { Folder->back(*this); };
      if (requestTargetChange(this, Back))
        Back();
    });
    InputBar->addWidget(FolderBack);
    InputIcon = new IconLabel(icon("file"), this);
    InputIcon->setObjectName(QStringLiteral("objectInputIcon"));
    InputBar->addWidget(InputIcon);
    Summary->setFont(TitleFont);
    InputBar->addWidget(Summary, 1);
    InputInfo = new ElidedLabel(this);
    InputInfo->setObjectName(QStringLiteral("objectInputInfo"));
    InputInfo->setProperty("statusLine", true);
    InputInfo->setTextInteractionFlags(Qt::TextSelectableByMouse);
    InputBar->addWidget(InputInfo, 1);
    Layout->addLayout(InputBar);
    ReportBody = new QWidget(this);
    Layout->addWidget(ReportBody, 1);
    Layout = new QVBoxLayout(ReportBody);
    Layout->setContentsMargins(0, 0, 0, 0);
    updateInputBar();
  } else {
    Layout->addWidget(Summary);
  }

  auto *Controls = new FlowLayout;
  auto *Search = new QHBoxLayout;
  auto *Commands = new QHBoxLayout;
  Commands->setSpacing(2);
  Slices = new QComboBox(this);
  Slices->setAccessibleName(tr("Architecture slice"));
  Slices->hide();
  Search->addWidget(Slices);
  Filter = makeFilterEdit(this);
  Filter->setObjectName(QStringLiteral("objectFilter"));
  Filter->setAccessibleName(tr("Filter fields"));
  Filter->setPlaceholderText(tr("Filter fields and press Enter"));
  Search->addWidget(Filter, 1);
  Controls->addLayout(Search);
  FindEditable = new QPushButton(tr("Find editable field"), this);
  FindEditable->setObjectName(QStringLiteral("objectFindEditable"));
  FindEditable->setToolTip(
      tr("Search this page and the first page of each visible table."));
  styleCommandButton(*FindEditable, toolIcon("search_bytes_next"));
  connect(FindEditable, &QPushButton::clicked, this,
          &ObjectInspectorView::findEditable);
  Controls->addWidget(FindEditable);
  setupEditCommands(Commands);
  auto *Settings = makeRowTool(this, toolIcon(QStringLiteral("options")));
  Settings->setToolTip(tr("Input options…"));
  Settings->setAccessibleName(Settings->toolTip());
  connect(Settings, &QToolButton::clicked, this,
          &ObjectInspectorView::changeOptions);
  Commands->addWidget(Settings);
  Cancel = new QPushButton(tr("Cancel"), this);
  Cancel->setObjectName(QStringLiteral("objectCancel"));
  styleCommandButton(*Cancel, "cancel");
  Commands->addWidget(Cancel);
  Controls->addLayout(Commands);
  Controls->setAlignment(Commands, Qt::AlignTrailing);
  Layout->addLayout(Controls);

  auto *Split = new QSplitter(Qt::Horizontal, this);
  Split->setHandleWidth(::neverd::limits::gui::kPaneGutter);
  auto *Sidebar = new QWidget(Split);
  auto *SidebarLayout = new QVBoxLayout(Sidebar);
  SidebarLayout->setContentsMargins(0, 0, 0, 0);
  StructureFilter = makeFilterEdit(Sidebar);
  StructureFilter->setObjectName(QStringLiteral("objectStructureFilter"));
  StructureFilter->setAccessibleName(tr("Filter structure tables"));
  StructureFilter->setPlaceholderText(tr("Filter tables"));
  SidebarLayout->addWidget(StructureFilter);
  Structure = new QTreeWidget(Sidebar);
  Structure->setObjectName(QStringLiteral("objectStructure"));
  Structure->setHeaderLabels({tr("Structure")});
  Structure->setRootIsDecorated(false);
  StructureHint = emptyStateLabel(*Structure, tr("No matching tables"),
                                  rowIcon(QStringLiteral("search_text")));
  StructureHint->setObjectName(QStringLiteral("objectStructureHint"));
  // Let the filter set the initial sidebar width, not QTreeView's generic
  // hint. The splitter still lets the reader give long table names room.
  Structure->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
  SidebarLayout->addWidget(Structure, 1);
  connect(StructureFilter, &QLineEdit::textChanged, this,
          &ObjectInspectorView::filterStructure);
  auto *Body = new QSplitter(Qt::Vertical, Split);
  Table = new QTableWidget(0, kColumnCount, Body);
  Table->setObjectName(QStringLiteral("objectFields"));
  Table->setHorizontalHeaderLabels(
      {tr("Field"), tr("Value"), tr("Size"), tr("Location"), tr("Status")});
  Table->setSelectionBehavior(QAbstractItemView::SelectRows);
  Table->setSelectionMode(QAbstractItemView::SingleSelection);
  Table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  Table->setAlternatingRowColors(true);
  Table->setShowGrid(false);
  Table->setWordWrap(false);
  Table->verticalHeader()->hide();
  // Scroll to the later columns rather than squeeze every field name
  // down to the width of the translated heading.
  Table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  auto *Header = Table->horizontalHeader();
  Header->setMinimumSectionSize(Header->defaultSectionSize());
  Header->setSectionResizeMode(kNameColumn, QHeaderView::Stretch);
  Table->setColumnWidth(
      kSizeColumn, QFontMetrics(codeColumnFont())
                       .horizontalAdvance(QStringLiteral(" 0xffffffff    ")));
  Table->setColumnHidden(kSizeColumn, true);
  if (InputBar) {
    // Reserve enough room for a full version plus the inline checkmark.
    // The name takes the spare space; the user can still resize the value.
    const auto Metrics = Table->fontMetrics();
    Table->setColumnWidth(
        kValueColumn,
        QFontMetrics(codeColumnFont())
            .horizontalAdvance(QStringLiteral(" 65535.65535.65535.65535    ")));
    const auto Example =
        formatRange(QStringLiteral("file"), QStringLiteral("0x00000000"),
                    QStringLiteral("0x00"));
    Table->setColumnWidth(
        kLocationColumn,
        Metrics.horizontalAdvance(QStringLiteral("  %1  ").arg(Example)));
  }
  Header->setSectionsClickable(true);
  auto *Delegate = new ValueDelegate(*this);
  Table->setItemDelegateForColumn(kValueColumn, Delegate);
  Table->setItemDelegateForColumn(kSizeColumn, Delegate);
  Table->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(Table, &QTableWidget::customContextMenuRequested, this,
          &ObjectInspectorView::fieldMenu);
  Edit->setShortcut(Qt::Key_F2);
  Edit->setShortcutContext(Qt::WidgetShortcut);
  Table->addAction(Edit);
  activateOnReturn(*Table);
  connect(Table, &QTableWidget::activated, this, [this] {
    if (Edit->isEnabled())
      focusEditor();
  });
  auto *Copy = new QShortcut(QKeySequence::Copy, Table);
  Copy->setContext(Qt::WidgetShortcut);
  connect(Copy, &QShortcut::activated, this, [this] {
    const auto Row = selection();
    if (!Row.isEmpty()) {
      QStringList Cells{
          Row["name"].toString(),
          copyValue(*Table->item(Table->currentRow(), kValueColumn))};
      if (directoryEntry(Row))
        Cells << Table->item(Table->currentRow(), kSizeColumn)->text();
      for (const auto &V : Row["encoding"].toArray())
        Cells << formatLocation(V.toObject(), LocationText::Raw);
      for (const auto &V : Row["target"].toArray())
        Cells << formatLocation(V.toObject(), LocationText::Raw);
      QApplication::clipboard()->setText(Cells.join(QLatin1Char('\t')));
    }
  });
  Details = new QTabWidget(Body);
  FieldDetails = new QPlainTextEdit(Details);
  FieldDetails->setObjectName(QStringLiteral("objectDetails"));
  FieldDetails->setReadOnly(true);
  FieldDetails->setUndoRedoEnabled(false);
  Hex = new QPlainTextEdit(Details);
  Hex->setObjectName(QStringLiteral("objectFileHex"));
  Hex->setFont(codeColumnFont());
  Hex->setReadOnly(true);
  Hex->setLineWrapMode(QPlainTextEdit::NoWrap);
  // These are reading modes, not commands. Keep their translated names
  // visible side by side even when the structure pane takes some width.
  Details->addTab(FieldDetails, tr("Details"));
  Details->addTab(Hex, tr("File Hex"));
  connect(&Theme::instance(), &Theme::changed, this, [this] {
    Hex->setFont(codeColumnFont());
    styleChangeBytes(FieldDetails);
    for (int I = 0; I < Table->rowCount(); ++I)
      styleFieldLabels(*Table, I);
    if (InputInfo && !browsingFolder())
      InputInfo->setFont(Hex->font());
  });
  Body->setStretchFactor(0, 2);
  Body->setStretchFactor(1, 1);
  Split->setStretchFactor(0, 0);
  Split->setStretchFactor(1, 1);
  if (InputBar) {
    // The table and details already scroll independently. Don't let their
    // combined preferred heights push the page controls below the dock.
    Split->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    Split->setMinimumHeight(Split->minimumSizeHint().height());
  }
  Layout->addWidget(Split, 1);

  auto *Footer = new FlowLayout;
  Previous = new QPushButton(tr("Previous"), this);
  Previous->setObjectName(QStringLiteral("objectPreviousPage"));
  Next = new QPushButton(tr("Next"), this);
  Next->setObjectName(QStringLiteral("objectNextPage"));
  Status = new QLabel(this);
  Status->setObjectName(QStringLiteral("objectStatus"));
  Status->setProperty("statusLine", true);
  Status->setTextFormat(Qt::PlainText);
  Status->setWordWrap(true);
  ShowEncoding = new QPushButton(tr("Field Hex"), this);
  ShowEncoding->setToolTip(tr("Show bytes encoding the field on disk"));
  ShowTarget = new QPushButton(tr("Target Hex"), this);
  ShowTarget->setToolTip(tr("Show the physical bytes referenced by the field"));
  Disassemble = new QPushButton(tr("Disassembly"), this);
  Extract = new QPushButton(tr("Extract Member…"), this);
  Extract->setObjectName(QStringLiteral("objectExtractMember"));
  Extract->hide();
  connect(Extract, &QPushButton::clicked, this,
          &ObjectInspectorView::extractMember);
  styleCommandButton(*Previous, toolIcon(isRightToLeft() ? "forward" : "back"));
  styleCommandButton(*Next, toolIcon(isRightToLeft() ? "back" : "forward"));
  styleCommandButton(*ShowEncoding, "bytes");
  styleCommandButton(*ShowTarget, "hex");
  styleCommandButton(*Disassemble, "jump_disassembly");
  styleCommandButton(*Extract, "file_produce");
  // Keep the range with its page buttons. Never leave it a sliver between
  // the two sets of commands: a short count used to occupy six lines.
  auto *Page = new QHBoxLayout;
  Page->addWidget(Previous);
  Page->addWidget(Next);
  Page->addWidget(Status, 1);
  Footer->addLayout(Page);
  auto *Actions = new FlowLayout;
  auto *HexActions = new QHBoxLayout;
  HexActions->addWidget(ShowEncoding);
  HexActions->addWidget(ShowTarget);
  Actions->addLayout(HexActions);
  if (Registry) {
    CompareCopy = new QPushButton(tr("Compare with original"), this);
    CompareCopy->setObjectName(QStringLiteral("objectCompareCopy"));
    styleCommandButton(*CompareCopy, "compare");
    connect(CompareCopy, &QPushButton::clicked, this,
            [this] { emit compareCopyRequested(Input, SavedPath); });
    Actions->addWidget(CompareCopy);
  }
  auto *OpenActions = new QHBoxLayout;
  OpenActions->addWidget(Disassemble);
  OpenActions->addWidget(Extract);
  Actions->addLayout(OpenActions);
  Footer->addLayout(Actions);
  Footer->setAlignment(Actions, Qt::AlignTrailing);
  Layout->addLayout(Footer);

  connect(Slices, &QComboBox::currentIndexChanged, this,
          &ObjectInspectorView::switchSlice);
  connect(Filter, &QLineEdit::returnPressed, this, [this] {
    Offset = 0;
    requestPage();
  });
  connect(Filter, &QLineEdit::textEdited, this, [this](const QString &Text) {
    if (Text.isEmpty()) {
      Offset = 0;
      requestPage();
    }
  });
  connect(Cancel, &QPushButton::clicked, this, [this] {
    if (!Active.isEmpty()) {
      if (Pending == Reply::Apply || Pending == Reply::Extract) {
        // A request to stop a write isn't proof that it stopped. Retain
        // its terminal reply, but do not let it resume an earlier quit.
        Stopping = true;
        AfterRequest = {};
        Client.request("cancel", {{"request_id", Active}});
        Cancel->setEnabled(false);
        return;
      }
      clearRequest();
      Status->setText(tr("Cancelled"));
      updateActions();
    }
  });
  connect(Structure, &QTreeWidget::currentItemChanged, this, [this] {
    if (Populating)
      return;
    Offset = 0;
    requestPage();
  });
  connect(Table, &QTableWidget::currentCellChanged, this,
          [this](int Row, int, int PreviousRow) {
            if (Row != PreviousRow)
              showField();
            else if (!Table->isColumnHidden(kSizeColumn))
              updateActions();
          });
  connect(Table->horizontalHeader(), &QHeaderView::sectionClicked, this,
          [this](int Column) {
            if (Column > kValueColumn)
              return;
            const QString Key =
                Column ? QStringLiteral("value") : QStringLiteral("name");
            Descending = Sort == Key && !Descending;
            Sort = Key;
            Table->horizontalHeader()->setSortIndicator(
                Column, Descending ? Qt::DescendingOrder : Qt::AscendingOrder);
            Table->horizontalHeader()->setSortIndicatorShown(true);
            Offset = 0;
            requestPage();
          });
  connect(Previous, &QPushButton::clicked, this, [this] {
    Offset = std::max<qint64>(0, Offset - kPageRows);
    requestPage();
  });
  connect(Next, &QPushButton::clicked, this, [this] {
    Offset += kPageRows;
    requestPage();
  });
  connect(ShowEncoding, &QPushButton::clicked, this, [this] {
    readBytes(location(selection(), "encoding", QStringLiteral("file")));
  });
  connect(ShowTarget, &QPushButton::clicked, this, [this] {
    readBytes(location(selection(), "target", QStringLiteral("file")));
  });
  connect(Disassemble, &QPushButton::clicked, this, [this] {
    const auto VA = location(selection(), "target", QStringLiteral("va"));
    bool OK = false;
    const auto Address = VA["start"].toString().toULongLong(&OK, 0);
    if (OK && canDisassemble())
      emit disassemblyRequested(Address);
  });
  connect(&Client, &EngineClient::message, this, &ObjectInspectorView::receive);
  connect(&Client, &EngineClient::failure, this, [this](const QString &Error) {
    Ready = false;
    AfterRequest = {};
    Stopping = false;
    Active.clear();
    Status->setText(Error);
    updateActions();
  });
  connect(&Client, &EngineClient::stopped, this, [this] {
    Ready = false;
    AfterRequest = {};
    Stopping = false;
    Active.clear();
    Status->setText(tr("Inspector worker stopped."));
    updateActions();
  });
  updateActions();
  Client.start(Worker);
}

void ObjectInspectorView::clearRequest() {
  AfterRequest = {};
  Stopping = false;
  if (!Active.isEmpty())
    Client.request("cancel", {{"request_id", Active}});
  Active.clear();
}

void ObjectInspectorView::updateInputBar(bool BackToFolder) {
  const QFileInfo Info(Input);
  const auto Path = QDir::toNativeSeparators(Input);
  const auto Name = Info.isRoot() ? Path : Info.fileName();
  // A short name gets its natural width. Long names share the line with
  // the path or format, without imposing a minimum width on the dock.
  if (InputBar && !Name.isEmpty())
    Summary->setMaximumWidth(
        Summary->fontMetrics()
            .size(Qt::TextSingleLine, singleLineDisplayText(Name))
            .width());
  Summary->setFullText(Name);
  Summary->setToolTip(Qt::convertFromPlainText(leftToRight(Path)));
  Summary->setAccessibleDescription(Path);
  if (!InputBar)
    return;
  const bool Empty = Input.isEmpty();
  EmptyHint->setVisible(Empty);
  InputIcon->setVisible(!Empty);
  Summary->setVisible(!Empty);
  InputInfo->setVisible(!Empty);
  // Directory-based artifacts and explicit profiles belong to the inspector.
  // A plain folder is just a local picker, even before the worker says hello.
  const auto Suffix = Info.suffix().toLower();
  const bool Browse =
      BackToFolder || (!Empty && InputOptions.isEmpty() && Info.isDir() &&
                       Suffix != "app" && Suffix != "smali");
  InputIcon->setIcon(Browse ? icon("folder") : fileIconForName(Info));
  const auto Parent = Browse && !Info.isRoot()
                          ? QDir::toNativeSeparators(Info.absolutePath())
                          : QString();
  InputInfo->setFont(Browse ? font() : codeColumnFont());
  InputInfo->setFullText(leftToRight(Parent));
  InputInfo->setToolTip(Qt::convertFromPlainText(leftToRight(Parent)));
  if (Browse) {
    clearRequest();
    Status->clear();
    if (!Folder) {
      Folder = new FolderPage(*this);
      layout()->addWidget(Folder);
    }
    Folder->showFolder(Input);
  }
  FolderBack->setVisible(Folder && !Folder->History.isEmpty());
  ReportBody->setVisible(!Empty && !Browse);
  if (Folder)
    Folder->setVisible(Browse);
  if (Browse && !Folder->Entries->isHidden())
    Folder->Entries->setFocus(Qt::OtherFocusReason);
  else if (Browse)
    Folder->Filter->setFocus(Qt::OtherFocusReason);
  else if (FolderBack->isVisible())
    Filter->setFocus(Qt::OtherFocusReason);
}

bool ObjectInspectorView::browsingFolder() const {
  return Folder && !Folder->isHidden();
}

bool ObjectInspectorView::event(QEvent *Event) {
  // Native editor shortcuts have priority; remaining commands belong
  // to this view, not to the native project behind it.
  if (InputBar && (Event->type() == QEvent::ShortcutOverride ||
                   Event->type() == QEvent::KeyPress)) {
    auto *Key = static_cast<QKeyEvent *>(Event);
    const bool Find = Key->matches(QKeySequence::Find);
    auto *Command =
        (Key->matches(QKeySequence::Save) || Key->matches(QKeySequence::SaveAs))
            ? Save
        : Key->matches(QKeySequence::Undo) ? Undo
        : Key->matches(QKeySequence::Redo) ? Redo
                                           : nullptr;
    if (Find || Command) {
      Key->accept();
      if (Event->type() == QEvent::KeyPress && !Key->isAutoRepeat()) {
        auto *Query = browsingFolder() ? Folder->Filter : Filter;
        if (Find && Query->isVisible()) {
          Query->setFocus(Qt::ShortcutFocusReason);
          Query->selectAll();
        } else if (Command && !browsingFolder() && Command->isEnabled()) {
          Command->trigger();
        }
      }
      return true;
    }
  }
  return QWidget::event(Event);
}

bool ObjectInspectorView::editOrCopyPending() const {
  return !Active.isEmpty() &&
         (Pending == Reply::Prepare || Pending == Reply::Apply ||
          Pending == Reply::Extract);
}

bool ObjectInspectorView::requestWorkbenchClose(QWidget *Owner) {
  const auto Retry = [this] { emit workbenchCloseReady(); };
  if (editOrCopyPending()) {
    if (!Stopping)
      AfterRequest = Retry;
    return false;
  }
  return requestTargetChange(Owner, Retry);
}

bool ObjectInspectorView::requestTargetChange(QWidget *Owner,
                                              std::function<void()> Resume) {
  // Focus may still be in the value cell when the window closes.
  if (Table->findChild<QLineEdit *>("objectValueEditor"))
    Table->setFocus(Qt::OtherFocusReason);
  if (editOrCopyPending()) {
    if (!Stopping && !AfterRequest)
      AfterRequest = [this, Owner, Resume] {
        if (requestTargetChange(Owner, Resume))
          Resume();
      };
    return false;
  }
  const auto &Edits = History.at(HistoryIndex);
  if (Edits.isEmpty() || Edits == Saved)
    return true;
  // Closing a tab hides it. A different page may still veto a quit, so
  // keep the edits until the workbench actually replaces this target.
  QMessageBox Question(
      QMessageBox::Question, tr("Object Inspector"),
      tr("Save changes to %1 as a new file?")
          .arg(leftToRight(QDir::toNativeSeparators(Input))),
      QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, Owner);
  Question.setTextFormat(Qt::PlainText);
  Question.setDefaultButton(QMessageBox::Save);
  const auto Choice = Question.exec();
  if (Choice == QMessageBox::Save)
    saveCopy(Owner, std::move(Resume));
  return Choice == QMessageBox::Discard;
}

void ObjectInspectorView::followTarget(const QString &Path, bool Reload) {
  // No project is different from closing a project: leaving the welcome
  // screen or restoring the desktop must not erase a standalone folder.
  if (Path.isEmpty() && !Following)
    return;
  if (Following && !Reload && Path == Input)
    return;
  Following = !Path.isEmpty();
  if (Folder)
    Folder->History.clear();
  openInput(Path);
}

void ObjectInspectorView::setInput(QString Path) {
  if (Following)
    return;
  if (InputBar && Path.endsWith(QLatin1Char('/')))
    Path = QDir::cleanPath(Path);
  if (Path == Input && !Active.isEmpty())
    return;
  const auto Open = [this, Path] {
    if (Folder)
      Folder->History.clear();
    openInput(Path);
  };
  if (requestTargetChange(this, Open))
    Open();
}

void ObjectInspectorView::openInput(QString Path, bool BackToFolder) {
  clearRequest();
  resetChanges();
  Input = std::move(Path);
  InputOptions = {};
  ArtifactSummary = {};
  Offset = Total = 0;
  Sort.clear();
  Descending = false;
  Populating = true;
  Filter->clear();
  StructureFilter->clear();
  StructureHint->hide();
  Table->horizontalHeader()->setSortIndicatorShown(false);
  Slices->clear();
  Slices->hide();
  Structure->clear();
  Table->setRowCount(0);
  Populating = false;
  FieldDetails->clear();
  Hex->clear();
  updateInputBar(BackToFolder);
  if (Ready)
    inspect();
  else if (!Input.isEmpty() && !browsingFolder())
    Status->setText(tr("Starting inspector worker…"));
  updateActions();
}

void ObjectInspectorView::setDisassemblyInput(QString Path) {
  DisassemblyInput = std::move(Path);
  updateActions();
}

QJsonObject ObjectInspectorView::options() const {
  auto Request = InputOptions;
  if (Slices->currentIndex() >= 0)
    Request["slice"] = Slices->currentData().toInt();
  return Request;
}

void ObjectInspectorView::send(Reply Kind, const QJsonObject &Options) {
  if (!Ready || Input.isEmpty())
    return;
  clearRequest();
  Pending = Kind;
  Active =
      Client.request(kObjectOperation, {{"path", Input}, {"options", Options}});
  auto Text = Kind == Reply::Apply ? tr("Saving…") : tr("Reading…");
  if (Kind == Reply::FindEditable)
    Text +=
        QLatin1Char(' ') + Structure->topLevelItem(FindTables.first())->text(0);
  Status->setText(Text);
  updateActions();
}

void ObjectInspectorView::inspect() {
  if (browsingFolder())
    return;
  if (!Input.isEmpty())
    send(Reply::Summary, options());
  else
    Status->clear();
}

QJsonObject ObjectInspectorView::pageOptions(int TableIndex,
                                             qint64 From) const {
  const auto *Item = Structure->topLevelItem(TableIndex);
  auto Request = options();
  Request["table"] = Item->data(0, Qt::UserRole).toString();
  Request["search"] = PageFilter;
  Request["offset"] = From;
  Request["limit"] = kPageRows;
  Request["sort"] = Sort;
  Request["descending"] = Descending;
  return Request;
}

void ObjectInspectorView::requestPage() {
  if (editOrCopyPending())
    return;
  const int Index = Structure->indexOfTopLevelItem(Structure->currentItem());
  if (Index < 0)
    return;
  // The field filter is applied on Return. An unfinished query shouldn't
  // give a different search scope on the other tables than on this page.
  PageFilter = Filter->text();
  Total = 0;
  const QSignalBlocker Block(Table);
  Table->setRowCount(0);
  send(Reply::Page, pageOptions(Index, Offset));
  showField();
}

void ObjectInspectorView::findEditable() {
  // Only a returned row knows if it's editable. Check the displayed page
  // first, then ask once per visible table, never walk a large table to EOF.
  const int Rows = Table->rowCount();
  for (int I = 1; I <= Rows; ++I) {
    const int Row = (Table->currentRow() + I) % Rows;
    const auto Field =
        Table->item(Row, kNameColumn)->data(Qt::UserRole).toJsonObject();
    if (editWidth(Field)) {
      Table->setCurrentCell(Row, kNameColumn);
      focusEditor();
      return;
    }
  }
  FindTables.clear();
  for (int I = 0; I < Structure->topLevelItemCount(); ++I) {
    const auto *Item = Structure->topLevelItem(I);
    if (!Item->isHidden() && (Item != Structure->currentItem() || Offset))
      FindTables.append(I);
  }
  findInNextTable();
}

void ObjectInspectorView::findInNextTable() {
  if (FindTables.isEmpty()) {
    Status->setText(tr("No editable fields on the pages checked."));
    updateActions();
    return;
  }
  send(Reply::FindEditable, pageOptions(FindTables.first(), 0));
}

bool ObjectInspectorView::canReadBytes(const QJsonObject &Range) const {
  return !Range.isEmpty() &&
         (!Range.contains("source") ||
          ArtifactSummary["parent_container"] == "app" ||
          (ArtifactSummary["format"] == "ios" &&
           ArtifactSummary["profile"] == ".app") ||
          (ArtifactSummary["format"] == "dyld-cache" &&
           Range["source"].toString().startsWith("dyld.subcache.")));
}

void ObjectInspectorView::extractMember() {
  const auto Row = selection();
  const auto Member = Row["evidence"].toObject().value("extract_member");
  const bool Container = ArtifactSummary["can_export_artifacts"].toBool();
  if (!Container && (Member.isUndefined() || Member.isNull()))
    return;
  const auto Destination = QFileDialog::getSaveFileName(
      this,
      Container ? tr("Export Artifacts to a New Directory")
                : tr("Extract Member"),
      Container ? QString() : QFileInfo(Row["name"].toString()).fileName(), {},
      nullptr, QFileDialog::DontConfirmOverwrite);
  if (Destination.isEmpty())
    return;
  auto Request = options();
  Request["action"] = "extract";
  if (!Container)
    Request["member"] = Member;
  Request["output"] = Destination;
  send(Reply::Extract, Request);
}

void ObjectInspectorView::readBytes(const QJsonObject &Range) {
  if (!canReadBytes(Range))
    return;
  bool OK = false;
  const auto Length = Range["size"].toString().toULongLong(&OK, 0);
  if (!OK || !Length)
    return;
  auto Bounded = Range;
  Bounded["size"] =
      QString::number(std::min<qulonglong>(Length, kHexDisplayBytes));
  send(Reply::Bytes, {{"action", "bytes"}, {"range", Bounded}});
}

void ObjectInspectorView::receive(const QJsonObject &Message) {
  if (Message["type"] == "hello") {
    Ready = Message["capabilities"].toArray().contains(kObjectOperation);
    if (Ready)
      inspect();
    else
      Status->setText(tr("Object Inspector is unavailable in this worker."));
    updateActions();
    return;
  }
  if (Active.isEmpty() || Message["request_id"].toString() != Active ||
      Message["status"] == "progress")
    return;
  Active.clear();
  auto Finish = std::exchange(AfterRequest, {});
  Stopping = false;
  const auto Report = Message["payload"].toObject();
  if (Message["status"] != "ok" || Report["status"] != "ok") {
    Destination.clear();
    PendingEdit = {};
    const auto fallback = tr("Object inspection failed.");
    Status->setText(
        Message["status"] == "ok"
            ? Report["diagnostic"].toObject()["message"].toString(fallback)
            : workerFailureText(Message, fallback));
    updateActions();
    return;
  }
  if (Pending == Reply::Summary) {
    showSummary(Report);
  } else if (Pending == Reply::Page) {
    showPage(Report);
    return;
  } else if (Pending == Reply::FindEditable) {
    const auto Index = FindTables.takeFirst();
    const auto Rows = Report["rows"].toArray();
    for (int I = 0; I < Rows.size(); ++I) {
      if (!editWidth(Rows.at(I).toObject()))
        continue;
      // A miss or cancellation must leave both panes untouched. Use the
      // page that qualified the row instead of starting another request.
      const QSignalBlocker Block(Structure);
      Structure->setCurrentItem(Structure->topLevelItem(Index));
      Offset = 0;
      showPage(Report, I);
      if (isAncestorOf(QApplication::focusWidget()))
        focusEditor();
      return;
    }
    findInNextTable();
    return;
  } else if (Pending == Reply::ReadValue) {
    const auto Bytes = Report["bytes"].toString();
    auto Row = selection();
    if (!editWidth(Row) || Bytes.size() != qsizetype(2 * editWidth(Row))) {
      Status->setText(tr("Object inspection failed."));
      updateActions();
      return;
    }
    Row["bytes"] = Bytes;
    Table->item(Table->currentRow(), kNameColumn)->setData(Qt::UserRole, Row);
    renderValue(Table->currentRow());
    Status->clear();
    updateActions();
    if (isAncestorOf(QApplication::focusWidget()))
      focusEditor(EditAsBytes);
    return;
  } else if (Pending == Reply::Prepare) {
    Binding = Report["plan"].toObject();
    if (Binding.isEmpty()) {
      Status->setText(tr("Object inspection failed."));
      updateActions();
      return;
    }
    if (!Destination.isEmpty()) {
      for (auto It = PendingEdit.begin(); It != PendingEdit.end(); ++It)
        Binding[It.key()] = It.value();
      PendingEdit = {};
      applyCopy();
      AfterRequest = std::move(Finish);
      return;
    }
    const auto Change = std::exchange(PendingEdit, {});
    commitValue(Change, Change["new_bytes"].toString());
  } else if (Pending == Reply::Extract) {
    Status->setText(ArtifactSummary["can_export_artifacts"].toBool()
                        ? tr("Exported validated artifacts.")
                        : tr("Extracted a validated member copy."));
  } else if (Pending == Reply::Apply) {
    if (!Report["published"].toBool()) {
      Status->setText(tr("Object inspection failed."));
      updateActions();
      return;
    }
    Saved = History.at(HistoryIndex);
    SavedPath = Destination;
    const auto SaveStatus = Report["signature_impact"] == "may_be_invalid"
                                ? tr("Saved %1 · Signature may be invalid")
                                : tr("Saved a validated copy: %1");
    Status->setText(
        SaveStatus.arg(leftToRight(QFileInfo(Destination).fileName())));
    Destination.clear();
  } else {
    const auto Loc = Report["range"].toObject();
    auto At = Loc["start"].toString().toULongLong(nullptr, 0);
    const auto Bytes =
        QByteArray::fromHex(Report["bytes"].toString().toLatin1());
    QString Text;
    for (qsizetype I = 0; I < Bytes.size(); I += 16) {
      Text += QStringLiteral("%1  %2\n")
                  .arg(QString::number(At + I, 16), 12, QLatin1Char('0'))
                  .arg(QString::fromLatin1(Bytes.mid(I, 16).toHex(' ')));
    }
    Hex->setPlainText(Text);
    Details->setCurrentWidget(Hex);
    Status->setText(formatLocation(Loc));
  }
  updateActions();
  if (Finish)
    Finish();
}

void ObjectInspectorView::showSummary(const QJsonObject &Report) {
  ArtifactSummary = Report["summary"].toObject();
  const auto &Source = ArtifactSummary;
  QStringList Parts;
  if (!InputBar)
    Parts.append(QFileInfo(Input).fileName());
  for (const auto Key : {"format", "profile", "architecture"})
    if (const auto Value = Source[Key].toString(); !Value.isEmpty())
      Parts.append(Value);
  for (const auto Key : {"entry_va", "entry_rva", "entry_vm", "entry_offset"}) {
    if (const auto Entry = Source[Key].toString(); !Entry.isEmpty()) {
      Parts.append(tr("Entry %1").arg(Entry));
      break;
    }
  }
  if (Source["signature"] == "present_unverified")
    Parts.append(tr("Signature present, unverified"));
  if (const auto EngineId = Source["engine_build_identity"].toObject();
      !EngineId.isEmpty()) {
    const auto State = EngineId["state"].toString();
    if (State != QLatin1String("unknown") && !State.isEmpty()) {
      QString Label = tr("Unreal Engine");
      if (const auto Ver = EngineId["version"].toString(); !Ver.isEmpty())
        Label += QLatin1Char(' ') + Ver;
      if (EngineId.contains(QLatin1String("changelist")) &&
          !EngineId["changelist"].isNull())
        Label += tr(" CL %1").arg(EngineId["changelist"].toInteger());
      const QString StateLabel =
          State == QLatin1String("exact")          ? tr("exact")
          : State == QLatin1String("declared_only") ? tr("declared only")
          : State == QLatin1String("conflict")      ? tr("conflict")
                                                    : State;
      Parts.append(tr("%1 (%2)").arg(Label, StateLabel));
    }
  }
  auto *Description = InputBar ? InputInfo : Summary;
  const auto Text = Parts.join(QStringLiteral("  ·  "));
  Description->setFullText(Text);
  Description->setToolTip(Qt::convertFromPlainText(
      InputBar ? Text
               : leftToRight(QDir::toNativeSeparators(Input)) +
                     QLatin1Char('\n') + Text));

  if (!Structure->topLevelItemCount()) {
    Populating = true;
    const auto Current = Source["slice"].toObject()["index"].toInt(-1);
    for (const auto &V : Source["slices"].toArray()) {
      const auto Slice = V.toObject();
      const auto Index = Slice["index"].toInt();
      Slices->addItem(
          tr("Slice %1 (%2)").arg(Index).arg(Slice["architecture"].toString()),
          Index);
      if (Index == Current)
        Slices->setCurrentIndex(Slices->count() - 1);
    }
    Slices->setVisible(Slices->count() > 0);
    const auto Tables = Report["tables"].toArray();
    for (const auto &V : Tables) {
      const auto Table = V.toObject();
      const auto Name = Table["name"].toString();
      const auto Title = tableTitle(Name);
      auto *Item = new QTreeWidgetItem(Structure, {Title});
      if (Title != Name)
        Item->setToolTip(0, Name);
      Item->setData(0, Qt::UserRole, Table["id"].toString());
    }
    Populating = false;
    filterStructure();
  }
}

void ObjectInspectorView::filterStructure() {
  if (Populating)
    return;
  const auto Text = StructureFilter->text();
  QTreeWidgetItem *First = nullptr;
  for (int I = 0; I < Structure->topLevelItemCount(); ++I) {
    auto *Item = Structure->topLevelItem(I);
    const bool Match = Item->text(0).contains(Text, Qt::CaseInsensitive) ||
                       Item->toolTip(0).contains(Text, Qt::CaseInsensitive) ||
                       Item->data(0, Qt::UserRole)
                           .toString()
                           .contains(Text, Qt::CaseInsensitive);
    Item->setHidden(!Match);
    if (Match && !First)
      First = Item;
  }
  const bool FilteredOut =
      !First && !Text.isEmpty() && Structure->topLevelItemCount() > 0;
  StructureHint->setVisible(FilteredOut);
  const auto *Current = Structure->currentItem();
  if (First && (!Current || Current->isHidden()))
    Structure->setCurrentItem(First);
  else if (!First && Ready && !Input.isEmpty() && !ArtifactSummary.isEmpty()) {
    if (Pending == Reply::Page)
      clearRequest();
    Structure->setCurrentItem(nullptr);
    Table->setRowCount(0);
    // A filter miss belongs under the filter, not at the opposite edge of
    // the window. An input with no tables still reports its own status.
    Status->setText(FilteredOut ? QString() : tr("No structure tables"));
    showField();
  }
}

void ObjectInspectorView::showPage(const QJsonObject &Report, int Current) {
  showSummary(Report);
  const auto Rows = Report["rows"].toArray();
  Total = Report["total"].toInteger();
  const QSignalBlocker Block(Table);
  // One active Edit command is enough for an entire table of stored
  // fields. Keep the finder and pencil cues for mixed pages only.
  const bool AllStored =
      !Rows.isEmpty() &&
      std::all_of(Rows.begin(), Rows.end(), [](const QJsonValue &V) {
        return V.toObject()["copy_edit"].isObject();
      });
  FindEditable->setVisible(!AllStored);
  const bool Directories =
      Report["table"] == "directories" && ArtifactSummary["format"] == "pe";
  Table->horizontalHeaderItem(kValueColumn)
      ->setText(Directories ? tr("Address") : tr("Value"));
  Table->setColumnHidden(kSizeColumn, !Directories);
  Table->setRowCount(static_cast<int>(Rows.size()));
  for (qsizetype I = 0; I < Rows.size(); ++I) {
    const auto Row = Rows.at(I).toObject();
    const auto File = location(Row, "encoding", QStringLiteral("file"));
    const auto Target = location(Row, "target", QStringLiteral("file"));
    auto *Name = new QTableWidgetItem(Row["name"].toString());
    Name->setData(Qt::UserRole, Row);
    Name->setFlags(Name->flags() & ~Qt::ItemIsEditable);
    if (!AllStored && editWidth(Row))
      Name->setIcon(icon(QStringLiteral("rename")));
    Table->setItem(I, kNameColumn, Name);
    Table->setItem(I, kValueColumn, new QTableWidgetItem);
    if (directoryEntry(Row))
      Table->setItem(I, kSizeColumn, new QTableWidgetItem);
    auto *Location =
        new QTableWidgetItem(formatLocation(File.isEmpty() ? Target : File));
    Location->setToolTip(Qt::convertFromPlainText(Location->text()));
    Location->setFlags(Location->flags() & ~Qt::ItemIsEditable);
    Table->setItem(I, kLocationColumn, Location);
    auto *State = new QTableWidgetItem;
    State->setFlags(State->flags() & ~Qt::ItemIsEditable);
    Table->setItem(I, kStateColumn, State);
    renderValue(I);
  }
  if (!Rows.isEmpty())
    Table->setCurrentCell(Current, kNameColumn);
  auto Text = Rows.isEmpty()
                  ? (PageFilter.isEmpty() ? tr("No items") : tr("No results"))
                  : tr("%1–%2 of %3")
                        .arg(Offset + 1)
                        .arg(Offset + Rows.size())
                        .arg(Total);
  const auto Diagnostics = Report["diagnostics"].toArray();
  if (!Diagnostics.isEmpty())
    Text += QStringLiteral("  ·  ") +
            Diagnostics.first().toObject()["message"].toString();
  Status->setText(Text);
  showField();
}

QJsonObject ObjectInspectorView::selection() const {
  const auto *Item = Table->item(Table->currentRow(), kNameColumn);
  return Item ? Item->data(Qt::UserRole).toJsonObject() : QJsonObject{};
}

bool ObjectInspectorView::canDisassemble() const {
  const auto Slice = ArtifactSummary.value("slice").toObject();
  if (!Slice.isEmpty() &&
      Slice.value("index") != ArtifactSummary.value("loader_default_slice"))
    return false;
  return !DisassemblyInput.isEmpty() &&
         QFileInfo(Input) == QFileInfo(DisassemblyInput) &&
         selection()["disassembly"].toBool();
}

void ObjectInspectorView::showField() {
  // Both byte views belong to one row, including a pending full-width
  // read for an editor. A late reply must not populate the next row.
  if (!Active.isEmpty() &&
      (Pending == Reply::Bytes || Pending == Reply::ReadValue)) {
    clearRequest();
    Status->setText(tr("Cancelled"));
  }
  Hex->clear();
  if (Details->currentWidget() == Hex)
    Details->setCurrentWidget(FieldDetails);
  const auto Row = selection();
  auto Text = Row["description"].toString();
  const auto Change = changeFor(Row);
  const bool Directory = directoryEntry(Row);
  if (Directory) {
    const auto Size = Table->item(Table->currentRow(), kSizeColumn)->text();
    const auto Address = Table->item(Table->currentRow(), kValueColumn)->text();
    const auto Pair = tr("%1 · Size: %2 (%3 bytes)")
                          .arg(Address, leftToRight(Size))
                          .arg(Size.toUInt(nullptr, 16));
    // A mapping diagnostic belongs to the original, not the pending pair.
    Text =
        Change.isEmpty() && Row["status"] != "ok" && Row["status"] != "absent"
            ? Pair + QLatin1Char('\n') + Text
            : Pair;
  }
  if (!Row.isEmpty()) {
    const auto State = !Change.isEmpty() ? tr("Edited")
                       : editWidth(Row)  ? tr("Editable")
                                         : tr("Read-only");
    Text = Text.isEmpty() ? State : State + QStringLiteral("  ·  ") + Text;
  }
  for (const auto &V : Row["encoding"].toArray())
    Text += tr("\nField: %1").arg(formatLocation(V.toObject()));
  for (const auto &V : Row["target"].toArray())
    Text +=
        (Change.isEmpty() ? tr("\nTarget: %1") : tr("\nOriginal target: %1"))
            .arg(formatLocation(V.toObject()));
  if (const auto Order = Row["byte_order"].toString(); !Order.isEmpty()) {
    const auto Label = Order == "little" ? tr("little-endian")
                       : Order == "big"  ? tr("big-endian")
                                         : Order;
    Text += tr("\nByte order: %1").arg(Label);
  }
  const auto DisplayBytes = [Directory](const QString &Bytes) {
    if (!Directory)
      return Bytes;
    return leftToRight(
        formatValue(ValueForm::Hex, Bytes.left(kDirectoryWordDigits)) +
        QStringLiteral("  |  ") +
        formatValue(ValueForm::Hex, Bytes.mid(kDirectoryWordDigits)));
  };
  if (Change.isEmpty()) {
    if (const auto Bytes = Row["bytes"].toString(); !Bytes.isEmpty())
      Text += tr("\nRaw bytes: %1").arg(DisplayBytes(Bytes));
  }
  if (Row["id"].isString())
    Text += tr("\nField ID: %1").arg(Row["id"].toString());
  // Start a fresh description: replacing the previous selection in place
  // can leave its last diff block's color role on the new first line.
  FieldDetails->setPlainText(Text.trimmed());
  QTextCursor Cursor(FieldDetails->document());
  if (!Change.isEmpty()) {
    Cursor.movePosition(QTextCursor::End);
    Cursor.insertBlock();
    Cursor.insertText(QStringLiteral("−  ") +
                      DisplayBytes(Change["old_bytes"].toString()));
    Cursor.block().setUserState(int(ColorRole::DiffRemoved));
    Cursor.insertBlock();
    Cursor.insertText(QStringLiteral("+  ") +
                      DisplayBytes(Change["new_bytes"].toString()));
    Cursor.block().setUserState(int(ColorRole::DiffAdded));
    styleChangeBytes(FieldDetails);
  }
  Cursor.movePosition(QTextCursor::Start);
  FieldDetails->setTextCursor(Cursor);
  updateActions();
}

void ObjectInspectorView::setupEditCommands(QHBoxLayout *Commands) {
  const auto Add = [this, Commands](const char *Name, const QIcon &Symbol,
                                    const QString &Text, bool Caption) {
    auto *Action = new QAction(Symbol, Text, this);
    Action->setObjectName(QString::fromLatin1(Name));
    auto *Button = makeRowTool(this, Action->icon());
    Button->setObjectName(Action->objectName() + QStringLiteral("Button"));
    Button->setDefaultAction(Action);
    Button->setAccessibleName(Text);
    if (Caption)
      Button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    Commands->addWidget(Button);
    return Action;
  };
  Edit = Add("objectEditValue", icon("rename"), tr("Edit value"), true);
  connect(Edit, &QAction::triggered, this, [this] { focusEditor(); });
  Undo = Add("objectUndo", toolIcon("undo"), tr("Undo"), false);
  connect(Undo, &QAction::triggered, this, [this] {
    --HistoryIndex;
    refreshChanges();
  });
  Redo = Add("objectRedo", toolIcon("redo"), tr("Redo"), false);
  connect(Redo, &QAction::triggered, this, [this] {
    ++HistoryIndex;
    refreshChanges();
  });
  Save = Add("objectSaveAs", icon("save"), tr("Save As…"), true);
  Save->setToolTip(tr("Save a new file without changing the original"));
  connect(Save, &QAction::triggered, this, [this] { saveCopy(this); });
}

void ObjectInspectorView::fieldMenu(const QPoint &Point) {
  const bool Keyboard = Point == QPoint(-1, -1);
  const auto Index = Keyboard ? Table->currentIndex() : Table->indexAt(Point);
  if (!Index.isValid())
    return;
  Table->setCurrentIndex(Index);
  const auto Row = selection();
  const auto Change = changeFor(Row);
  auto *Menu = new QMenu(Table);
  Menu->setObjectName(QStringLiteral("objectFieldMenu"));
  Menu->setAttribute(Qt::WA_DeleteOnClose);
  Menu->addAction(Edit);
  const auto Bytes = Change["new_bytes"].toString(Row["bytes"].toString());
  const bool Directory = directoryEntry(Row);
  const bool Size = Directory && Index.column() == kSizeColumn;
  if (Edit->isEnabled()) {
    if (Directory)
      Menu->addAction(
          icon("rename"), Size ? tr("Edit address") : tr("Edit size"), this,
          [this, Size] {
            Table->setCurrentCell(Table->currentRow(),
                                  Size ? kValueColumn : kSizeColumn);
            focusEditor();
          });
    if (Directory || (valueForm(Row, Bytes) != ValueForm::Hex &&
                      Row["id"] != "evm.annotation.label")) {
      const auto Label = Directory ? tr("Edit all %1 bytes").arg(editWidth(Row))
                                   : tr("Edit as hex");
      auto *Raw = Menu->addAction(icon("bytes"), Label, this,
                                  [this] { focusEditor(true); });
      Raw->setObjectName(QStringLiteral("objectEditBytes"));
    }
    if (!Change.isEmpty())
      Menu->addAction(icon("undo"),
                      Directory ? tr("Restore original entry")
                                : tr("Restore original value"),
                      this, [this, Row, Change] {
                        commitValue(Row, Change["old_bytes"].toString());
                      });
  } else if (FindEditable->isEnabled()) {
    Menu->addAction(FindEditable->icon(), FindEditable->text(), FindEditable,
                    &QPushButton::click);
  }
  Menu->addSeparator();
  const auto Value =
      copyValue(*Table->item(Index.row(), Size ? kSizeColumn : kValueColumn));
  Menu->addAction(rowIcon("copy"), tr("Copy value"), this,
                  [Value] { QApplication::clipboard()->setText(Value); });
  if (ShowEncoding->isEnabled())
    Menu->addAction(ShowEncoding->icon(), ShowEncoding->text(), ShowEncoding,
                    &QPushButton::click);
  // A delayed popup must not send an edit to a different page or target.
  connect(Table->model(), &QAbstractItemModel::rowsAboutToBeRemoved, Menu,
          &QMenu::close);
  const auto At = Keyboard ? Table->visualRect(Index).center() : Point;
  Menu->popup(Table->viewport()->mapToGlobal(At));
}

void ObjectInspectorView::focusEditor(bool Bytes) {
  if (!Edit->isEnabled() || !isVisible())
    return;
  const auto Row = selection();
  const auto Width = editWidth(Row);
  if (!Width)
    return;
  EditAsBytes = Bytes;
  Details->setCurrentWidget(FieldDetails);
  Table->setFocus(Qt::OtherFocusReason);
  const auto Change = changeFor(Row);
  if (Change.isEmpty() &&
      Row["bytes"].toString().size() != qsizetype(Width * 2)) {
    // The report contains only a prefix for a large field. Fetch its full
    // value once and invalidate the reply if selection or target changes.
    const auto Range = location(Row, "encoding", QStringLiteral("file"));
    send(Reply::ReadValue, {{"action", "bytes"}, {"range", Range}});
    return;
  }
  const bool Size =
      !Bytes && Table->currentColumn() == kSizeColumn && directoryEntry(Row);
  Table->setCurrentCell(Table->currentRow(), Size ? kSizeColumn : kValueColumn);
  Table->scrollToItem(Table->currentItem());
  Table->editItem(Table->currentItem());
  EditAsBytes = false;
}

void ObjectInspectorView::commitValue(const QJsonObject &Row,
                                      const QString &HexValue) {
  if (!Active.isEmpty() || !editWidth(Row))
    return;
  const auto Current = changeFor(Row);
  const auto Original = Current["old_bytes"].toString(Row["bytes"].toString());
  if (HexValue == Current["new_bytes"].toString(Original))
    return;
  if (Binding.isEmpty()) {
    // Bind the first change to this exact input, not to a path that may
    // name a different file by the time the user decides to save.
    PendingEdit = Row;
    PendingEdit["new_bytes"] = HexValue;
    auto Request = options();
    Request["action"] = "prepare";
    send(Reply::Prepare, Request);
    return;
  }
  auto Edits = History.at(HistoryIndex);
  QJsonObject Edit{
      {"field", Row["id"]}, {"old_bytes", Original}, {"new_bytes", HexValue}};
  if (const auto Copy = Row["copy_edit"].toObject(); !Copy.isEmpty()) {
    Edit["kind"] = "stored_field";
    Edit["table"] = Copy["table"];
  }
  if (Current.isEmpty())
    Edits.append(Edit);
  else {
    for (qsizetype I = 0; I < Edits.size(); ++I) {
      if (Edits.at(I).toObject()["field"] != Row["id"])
        continue;
      if (HexValue == Original)
        Edits.removeAt(I);
      else
        Edits.replace(I, Edit);
      break;
    }
  }
  History.resize(HistoryIndex + 1);
  History.append(std::move(Edits));
  ++HistoryIndex;
  refreshChanges();
}

void ObjectInspectorView::resetChanges() {
  History = {QJsonArray{}};
  HistoryIndex = 0;
  Saved = {};
  SavedPath.clear();
  PendingEdit = {};
  Binding = {};
  Destination.clear();
}

QJsonObject ObjectInspectorView::changeFor(const QJsonObject &Row) const {
  if (editWidth(Row))
    for (const auto &Item : History.at(HistoryIndex)) {
      const auto Edit = Item.toObject();
      if (Edit["field"] == Row["id"])
        return Edit;
    }
  return {};
}

void ObjectInspectorView::renderValue(int Index) {
  const auto Row =
      Table->item(Index, kNameColumn)->data(Qt::UserRole).toJsonObject();
  const auto Change = changeFor(Row);
  const auto Width = editWidth(Row);
  const auto Bytes = Change["new_bytes"].toString(Row["bytes"].toString());
  auto *Value = Table->item(Index, kValueColumn);
  // For a note, the wire value may describe the length rather than the
  // contents. Show the same value on both sides of an edit or an undo.
  const auto Format = Row["copy_edit"].toObject()["format"].toString();
  const bool Directory = directoryEntry(Row);
  if (Directory) {
    // The certificate entry stores a physical file offset, never an RVA.
    const auto Kind = Row["id"] == "pe.directory.4" ? tr("File offset")
                                                    : QStringLiteral("RVA");
    const auto Address =
        formatValue(ValueForm::Little, Bytes.left(kDirectoryWordDigits));
    Value->setData(Qt::UserRole, Address);
    Value->setText(Kind + QLatin1Char(' ') + leftToRight(Address));
    auto *Size = Table->item(Index, kSizeColumn);
    Size->setText(
        formatValue(ValueForm::Little, Bytes.mid(kDirectoryWordDigits)));
    Size->setToolTip(tr("%1 bytes").arg(Size->text().toUInt(nullptr, 16)));
    Size->setFlags(Size->flags().setFlag(Qt::ItemIsEditable, Width > 0));
  } else {
    // Keep a record's summary (e.g. a section size) until a raw edit.
    const bool Encoded = Format != "record" || !Change.isEmpty();
    Value->setText(Width && Encoded && Bytes.size() == qsizetype(2 * Width)
                       ? formatValue(valueForm(Row, Bytes), Bytes)
                       : Row["value"].toString());
  }
  Value->setToolTip(Qt::convertFromPlainText(Value->text()));
  Value->setFlags(Value->flags().setFlag(Qt::ItemIsEditable, Width > 0));
  auto *State = Table->item(Index, kStateColumn);
  const auto Status = Row["status"].toString();
  State->setText(!Change.isEmpty()    ? tr("Edited")
                 : Status != "ok"     ? describeStatus(Status)
                 : Directory && Width ? QStringLiteral("2 × uint32")
                 : Format == "uint"   ? QStringLiteral("uint%1").arg(Width * 8)
                 : Format == "record" ? tr("%1 bytes").arg(Width)
                 : Width              ? tr("Editable")
                                      : tr("Read-only"));
  State->setData(Qt::UserRole, !Change.isEmpty());
  styleFieldLabels(*Table, Index);
}

void ObjectInspectorView::refreshChanges() {
  const QSignalBlocker Block(Table);
  for (int Index = 0; Index < Table->rowCount(); ++Index)
    renderValue(Index);
  const auto Count = History.at(HistoryIndex).size();
  Status->setText(Count ? tr("Modified fields: %1").arg(Count)
                        : tr("Original values restored."));
  showField();
}

void ObjectInspectorView::saveCopy(QWidget *Owner,
                                   std::function<void()> Resume) {
  if (!Save->isEnabled())
    return;
  const bool Special = History.at(HistoryIndex).isEmpty();
  QJsonObject Overrides;
  if (Special && ArtifactSummary["format"] == "model") {
    bool Accepted = false;
    const QStringList Choices{
        tr("Copy original bytes"), tr("Reconstruct and keep templates"),
        tr("Remove chat template"), tr("Replace chat template")};
    const auto Selected = QInputDialog::getItem(
        Owner, tr("Save As…"), tr("Operation"), Choices, 0, false, &Accepted);
    if (!Accepted)
      return;
    const auto Index = Choices.indexOf(Selected);
    if (Index > 0) {
      QJsonObject Policy;
      Policy["template_policy"] = Index == 1   ? "keep"
                                  : Index == 2 ? "remove"
                                               : "replace";
      if (Index == 3) {
        const auto Text = QInputDialog::getMultiLineText(
            Owner, tr("Replace chat template"), tr("New template text"), {},
            &Accepted);
        if (!Accepted)
          return;
        Policy["template_text"] = Text;
      }
      Overrides = {{"mode", "gguf_reconstruction"}, {"policy", Policy}};
    }
  } else if (Special && ArtifactSummary["format"] == "web") {
    bool Accepted = false;
    const QStringList Passes{"constant_folding", "string_recovery",
                             "scope_renaming", "boolean_branches"};
    const auto Pass = QInputDialog::getItem(
        Owner, tr("Save As…"), tr("Rewrite pass"), Passes, 0, false, &Accepted);
    if (!Accepted)
      return;
    Overrides["pass"] = Pass;
  }
  const QFileInfo File(Input);
  auto Name = File.completeBaseName() + QStringLiteral(".edited");
  if (!File.suffix().isEmpty())
    Name += QLatin1Char('.') + File.suffix();
  Destination = QFileDialog::getSaveFileName(
      Owner, tr("Save As…"), File.dir().filePath(Name), {}, nullptr,
      QFileDialog::DontConfirmOverwrite);
  if (Destination.isEmpty())
    return;
  if (QFileInfo::exists(Destination)) {
    Status->setText(
        tr("Choose a new filename. Existing files are not replaced."));
    Destination.clear();
    return;
  }
  if (Special) {
    PendingEdit = std::move(Overrides);
    auto Request = options();
    Request["action"] = "prepare";
    send(Reply::Prepare, Request);
  } else {
    const bool Signed = ArtifactSummary["signature"] == "present_unverified";
    if (Signed) {
      QMessageBox Confirm(QMessageBox::Warning, tr("Save As…"),
                          tr("Changes may invalidate the signature on the "
                             "copy. The original file will not change."),
                          QMessageBox::Save | QMessageBox::Cancel, Owner);
      Confirm.setDefaultButton(QMessageBox::Cancel);
      if (Confirm.exec() != QMessageBox::Save) {
        Destination.clear();
        return;
      }
    }
    applyCopy(Signed);
  }
  AfterRequest = std::move(Resume);
}

void ObjectInspectorView::applyCopy(bool ConfirmedSignatureImpact) {
  auto Request = options();
  if (ConfirmedSignatureImpact)
    Request["acknowledge_signature_impact"] = true;
  auto Changes = Binding;
  Changes["operations"] = History.at(HistoryIndex);
  Request["plan"] = Changes;
  Request["action"] = "apply";
  Request["output"] = Destination;
  send(Reply::Apply, Request);
}

void ObjectInspectorView::switchSlice(int Index) {
  if (Populating || Index < 0)
    return;
  const int Previous =
      Slices->findData(ArtifactSummary["slice"].toObject()["index"].toInt(-1));
  const QSignalBlocker Block(Slices);
  if (Previous >= 0)
    Slices->setCurrentIndex(Previous);
  const auto Select = [this, Index] {
    const QSignalBlocker Block(Slices);
    Slices->setCurrentIndex(Index);
    resetChanges();
    Offset = 0;
    requestPage();
  };
  if (requestTargetChange(this, Select))
    Select();
}

void ObjectInspectorView::changeOptions() {
  if (editOrCopyPending())
    return;
  QDialog Dialog(this);
  Dialog.setWindowTitle(tr("Artifact input options"));
  Dialog.setWindowIcon(icon("options"));
  auto *Layout = new QFormLayout(&Dialog);
  Layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  Layout->setRowWrapPolicy(QFormLayout::WrapLongRows);
  QComboBox Family;
  for (const auto *Kind :
       {"auto", "raw", "elf", "dyld-cache", "sbf", "evm", "model", "web", "jvm",
        "python", "lua", "android", "ios"})
    Family.addItem(QString::fromLatin1(Kind));
  Family.setCurrentText(
      InputOptions["input_kind"].toString(QStringLiteral("auto")));
  QLineEdit Profile(InputOptions["profile"].toString());
  QLineEdit Member(InputOptions["member"].toVariant().toString());
  QLineEdit Contract(InputOptions["contract"].toString());
  QLineEdit Hardfork(InputOptions["hardfork"].toString());
  QLineEdit Initializer(InputOptions["initializer"].toString());
  const auto Mapping = InputOptions["mapping"].toObject();
  QLineEdit Architecture(Mapping["architecture"].toString());
  QLineEdit Base(Mapping["base"].toString());
  // Reserve a full address and its text insets even with long form labels.
  Base.setMinimumWidth(Base.fontMetrics().horizontalAdvance(
      QStringLiteral("  0xFFFFFFFFFFFFFFFF  ")));
  QLineEdit Offset(Mapping["file_offset"].toString());
  QLineEdit Size(Mapping["size"].toString());
  Layout->addRow(tr("Input kind"), &Family);
  Layout->addRow(tr("Profile"), &Profile);
  Layout->addRow(tr("Member or package"), &Member);
  Layout->addRow(tr("EVM contract"), &Contract);
  Layout->addRow(tr("EVM hardfork"), &Hardfork);
  Layout->addRow(tr("Tauri initializer VA"), &Initializer);
  Layout->addRow(tr("Raw architecture"), &Architecture);
  Layout->addRow(tr("Raw base address"), &Base);
  Layout->addRow(tr("Raw file offset"), &Offset);
  Layout->addRow(tr("Raw byte count"), &Size);
  auto *Buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &Dialog);
  connect(Buttons, &QDialogButtonBox::accepted, &Dialog, &QDialog::accept);
  connect(Buttons, &QDialogButtonBox::rejected, &Dialog, &QDialog::reject);
  Layout->addRow(Buttons);
  Dialog.resize(Dialog.sizeHint().expandedTo(
      QSize(::neverd::limits::gui_config::kMainWindowInputDialogWidth, 0)));
  if (Dialog.exec() != QDialog::Accepted)
    return;
  QJsonObject Options;
  const auto Kind = Family.currentText();
  if (Kind != "auto")
    Options["input_kind"] = Kind;
  for (const auto &[Key, Value] :
       {std::pair{"profile", Profile.text()},
        std::pair{"contract", Contract.text()},
        std::pair{"hardfork", Hardfork.text()},
        std::pair{"initializer", Initializer.text()}})
    if (!Value.isEmpty())
      Options[Key] = Value;
  if (!Member.text().isEmpty()) {
    bool Number = false;
    const auto Index = Member.text().toInt(&Number);
    Options["member"] = Number ? QJsonValue(Index) : QJsonValue(Member.text());
  }
  if (Kind == "raw") {
    Options["mapping"] = QJsonObject{{"architecture", Architecture.text()},
                                     {"base", Base.text()}};
    auto Mapping = Options["mapping"].toObject();
    if (!Offset.text().isEmpty())
      Mapping["file_offset"] = Offset.text();
    if (!Size.text().isEmpty())
      Mapping["size"] = Size.text();
    Options["mapping"] = Mapping;
  }
  if (Options == InputOptions)
    return;
  if (requestTargetChange(this, [this, Options] { setOptions(Options); }))
    setOptions(Options);
}

void ObjectInspectorView::setOptions(const QJsonObject &Options) {
  resetChanges();
  InputOptions = Options;
  ArtifactSummary = {};
  Offset = Total = 0;
  StructureHint->hide();
  Populating = true;
  Slices->clear();
  Slices->hide();
  Structure->clear();
  Table->setRowCount(0);
  Populating = false;
  showField();
  updateInputBar();
  inspect();
  updateActions();
}

void ObjectInspectorView::updateActions() {
  const bool Idle = Active.isEmpty();
  // Keep the page and its selectors in sync while requestPage() is blocked.
  const bool CanChangePage =
      !editOrCopyPending() && (Idle || Pending != Reply::FindEditable);
  Slices->setEnabled(CanChangePage);
  Structure->setEnabled(CanChangePage);
  StructureFilter->setEnabled(CanChangePage);
  Filter->setEnabled(CanChangePage);
  Table->horizontalHeader()->setSectionsClickable(CanChangePage);
  if (InputBar)
    FolderBack->setEnabled(CanChangePage);
  const auto Row = selection();
  const bool HasInput = Ready && !Input.isEmpty();
  const bool HasTable = HasInput && Structure->currentItem();
  FindEditable->setEnabled(Idle && HasTable);
  Edit->setEnabled(HasInput && Idle && editWidth(Row));
  if (directoryEntry(Row))
    Edit->setText(Table->currentColumn() == kSizeColumn ? tr("Edit size")
                                                        : tr("Edit address"));
  else
    Edit->setText(Row["copy_edit"].toObject()["format"] == "record"
                      ? tr("Edit as hex")
                      : tr("Edit value"));
  Edit->setToolTip(Edit->isEnabled() ? Edit->text() : tr("Read-only"));
  Undo->setEnabled(Idle && HistoryIndex > 0);
  Redo->setEnabled(Idle && HistoryIndex + 1 < History.size());
  const auto Format = ArtifactSummary["format"].toString();
  if (CompareCopy) {
    // This action is about the last validated pair, not a new unsaved
    // draft. Undoing a later edit can bring that exact pair back.
    const auto Architecture = ArtifactSummary["architecture"].toString();
    const bool Native = (Format == "pe" || Format == "elf" ||
                         Format == "macho" || Format == "coff") &&
                        (Architecture == "x86_64" || Architecture == "i386" ||
                         Architecture == "x86" || Architecture == "aarch64" ||
                         Architecture == "arm64");
    CompareCopy->setVisible(HasInput && Native && !SavedPath.isEmpty() &&
                            !Saved.isEmpty() &&
                            Saved == History.at(HistoryIndex));
    CompareCopy->setEnabled(Idle);
  }
  Save->setEnabled(HasInput && Idle &&
                   (!History.at(HistoryIndex).isEmpty() || Format == "model" ||
                    Format == "web"));
  Cancel->setVisible(!Idle);
  Cancel->setEnabled(!Idle && !Stopping);
  // A page request clears the rows before the new count arrives. Keep the
  // buttons in place, disabled, until we know whether the list still pages.
  if (Idle || !HasTable) {
    const bool Paged = HasTable && (Offset > 0 || Total > kPageRows);
    Previous->setVisible(Paged);
    Next->setVisible(Paged);
  }
  Previous->setEnabled(Idle && HasTable && Offset > 0);
  Next->setEnabled(Idle && HasTable && Offset + kPageRows < Total);
  for (auto *Button : {ShowEncoding, ShowTarget, Disassemble})
    Button->setVisible(HasTable);
  const auto Encoding = location(Row, "encoding", QStringLiteral("file"));
  const auto Target = location(Row, "target", QStringLiteral("file"));
  ShowEncoding->setEnabled(Idle && canReadBytes(Encoding));
  ShowTarget->setEnabled(Idle && canReadBytes(Target));
  const auto Member = Row["evidence"].toObject().value("extract_member");
  const bool Container = ArtifactSummary["can_export_artifacts"].toBool();
  Extract->setVisible(Container || (!Member.isUndefined() && !Member.isNull()));
  Extract->setText(Container ? tr("Export Artifacts…") : tr("Extract Member…"));
  Extract->setEnabled(Idle && HasInput);
  Disassemble->setEnabled(Idle && canDisassemble());
  Disassemble->setToolTip(
      Row["disassembly"].toBool()
          ? tr("Open the mapped location in Disassembly")
          : tr("This field has no mapped instruction destination"));
}

} // namespace neverd::gui
