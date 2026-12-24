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
#include "DiagnosticText.h"
#include "EmptyState.h"
#include "FlowLayout.h"
#include "Icons.h"
#include "WorkbenchStyle.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextCursor>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace neverd::gui {
namespace {
constexpr int kPageRows = 100;
constexpr int kHexDisplayBytes = 256;
constexpr auto kObjectOperation = "object_inspect";

QJsonObject location(const QJsonObject &Field, const char *Key,
                     const QString &Kind) {
  for (const auto &V : Field[Key].toArray()) {
    auto L = V.toObject();
    if (L["kind"] == Kind)
      return L;
  }
  return {};
}

QString formatLocation(const QJsonObject &Loc) {
  if (Loc.isEmpty())
    return {};
  auto Text = QStringLiteral("%1 %2 (+%3)")
                  .arg(Loc["kind"].toString(), Loc["start"].toString(),
                       Loc["size"].toString());
  if (const auto Source = Loc["source"].toString(); !Source.isEmpty())
    Text += QStringLiteral(" · ") + Source;
  return Text;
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
  return State;
}
} // namespace

ObjectInspectorView::ObjectInspectorView(const QString &Worker, QWidget *Parent)
    : QWidget(Parent) {
  setObjectName(QStringLiteral("objectInspector"));
  auto *Layout = new QVBoxLayout(this);
  Summary = new QLabel(this);
  Summary->setObjectName(QStringLiteral("objectSummary"));
  Summary->setTextFormat(Qt::PlainText);
  Summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
  Summary->setWordWrap(true);
  Layout->addWidget(Summary);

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
  PlanMenu = makeRowTool(this, icon(QStringLiteral("extensions_tasks")));
  PlanMenu->setText(tr("Edit Plan"));
  PlanMenu->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  PlanMenu->setPopupMode(QToolButton::InstantPopup);
  setupPlanMenu();
  Commands->addWidget(PlanMenu);
  auto *Settings = new QPushButton(tr("Input options…"), this);
  styleCommandButton(*Settings, "options");
  connect(Settings, &QPushButton::clicked, this,
          &ObjectInspectorView::changeOptions);
  Commands->addWidget(Settings);
  Cancel = new QPushButton(tr("Cancel"), this);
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
  Table = new QTableWidget(0, 4, Body);
  Table->setObjectName(QStringLiteral("objectFields"));
  Table->setHorizontalHeaderLabels(
      {tr("Field"), tr("Value"), tr("Location"), tr("Status")});
  Table->setSelectionBehavior(QAbstractItemView::SelectRows);
  Table->setSelectionMode(QAbstractItemView::SingleSelection);
  Table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  Table->setAlternatingRowColors(true);
  Table->verticalHeader()->hide();
  // Scroll to the later columns rather than squeeze every field name
  // down to the width of the translated heading.
  Table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  auto *Header = Table->horizontalHeader();
  Header->setMinimumSectionSize(Header->defaultSectionSize());
  Header->setSectionResizeMode(0, QHeaderView::Stretch);
  Header->setSectionsClickable(true);
  auto *Copy = new QShortcut(QKeySequence::Copy, Table);
  connect(Copy, &QShortcut::activated, this, [this] {
    const auto Row = selection();
    if (!Row.isEmpty()) {
      QStringList Cells{Row["name"].toString(), Row["value"].toString()};
      for (const auto &V : Row["encoding"].toArray())
        Cells << formatLocation(V.toObject());
      for (const auto &V : Row["target"].toArray())
        Cells << formatLocation(V.toObject());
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
  Hex->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
  Hex->setReadOnly(true);
  Hex->setLineWrapMode(QPlainTextEdit::NoWrap);
  // These are reading modes, not commands. Keep their translated names
  // visible side by side even when the structure pane takes some width.
  Details->addTab(FieldDetails, tr("Details"));
  Details->addTab(Hex, tr("File Hex"));
  EditPreview = new QPlainTextEdit(Details);
  EditPreview->setObjectName(QStringLiteral("objectEditPreview"));
  EditPreview->setReadOnly(true);
  Details->addTab(EditPreview, tr("Edit Preview"));
  Body->setStretchFactor(0, 2);
  Body->setStretchFactor(1, 1);
  Split->setStretchFactor(0, 0);
  Split->setStretchFactor(1, 1);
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
  styleCommandButton(*Previous, isRightToLeft() ? "forward" : "back");
  styleCommandButton(*Next, isRightToLeft() ? "back" : "forward");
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
  auto *OpenActions = new QHBoxLayout;
  OpenActions->addWidget(Disassemble);
  OpenActions->addWidget(Extract);
  Actions->addLayout(OpenActions);
  Footer->addLayout(Actions);
  Footer->setAlignment(Actions, Qt::AlignTrailing);
  Layout->addLayout(Footer);

  connect(Slices, &QComboBox::currentIndexChanged, this, [this] {
    if (!Populating) {
      invalidatePreview();
      Offset = 0;
      requestPage();
    }
  });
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
          [this] { showField(); });
  connect(Table->horizontalHeader(), &QHeaderView::sectionClicked, this,
          [this](int Column) {
            if (Column > 1)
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
    Active.clear();
    Status->setText(Error);
    updateActions();
  });
  connect(&Client, &EngineClient::stopped, this, [this] {
    Ready = false;
    Active.clear();
    Status->setText(tr("Inspector worker stopped."));
    updateActions();
  });
  updateActions();
  Client.start(Worker);
}

void ObjectInspectorView::clearRequest() {
  if (!Active.isEmpty())
    Client.request("cancel", {{"request_id", Active}});
  Active.clear();
}

void ObjectInspectorView::setInput(QString Path) {
  if (Path == Input)
    return;
  clearRequest();
  invalidatePreview();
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
  Summary->setText(QFileInfo(Input).fileName());
  if (Ready)
    inspect();
  else if (!Input.isEmpty())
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
  Status->setText(tr("Reading…"));
  updateActions();
}

void ObjectInspectorView::inspect() {
  if (!Input.isEmpty())
    send(Reply::Summary, options());
  else
    Status->setText(tr("Choose a file to inspect from the File menu."));
}

void ObjectInspectorView::requestPage() {
  if (!Active.isEmpty() &&
      (Pending == Reply::Apply || Pending == Reply::Extract))
    return;
  auto *Item = Structure->currentItem();
  if (!Item)
    return;
  auto Request = options();
  Request["table"] = Item->data(0, Qt::UserRole).toString();
  Request["search"] = Filter->text();
  Request["offset"] = Offset;
  Request["limit"] = kPageRows;
  Request["sort"] = Sort;
  Request["descending"] = Descending;
  Total = 0;
  const QSignalBlocker Block(Table);
  Table->setRowCount(0);
  send(Reply::Page, Request);
  showField();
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
  const auto Report = Message["payload"].toObject();
  if (Message["status"] != "ok" || Report["status"] != "ok") {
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
  } else if (Pending == Reply::StageBytes) {
    const auto Field = std::exchange(PendingField, {});
    stageBytes(Field, Report["bytes"].toString());
  } else if (Pending == Reply::Prepare) {
    auto New = Report["plan"].toObject();
    for (auto It = PlanOptions.begin(); It != PlanOptions.end(); ++It)
      New[It.key()] = It.value();
    PlanOptions = {};
    resetPlan(New);
    if (PendingEdit.isEmpty())
      Status->setText(tr("Edit plan ready."));
    else {
      recordEdit(PendingEdit);
      PendingEdit = {};
    }
  } else if (Pending == Reply::Extract) {
    Status->setText(ArtifactSummary["can_export_artifacts"].toBool()
                        ? tr("Exported validated artifacts.")
                        : tr("Extracted a validated member copy."));
  } else if (Pending == Reply::Preview || Pending == Reply::Apply) {
    FreshPreview = Pending == Reply::Preview;
    showPreview(Report);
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
}

void ObjectInspectorView::showSummary(const QJsonObject &Report) {
  ArtifactSummary = Report["summary"].toObject();
  const auto &Source = ArtifactSummary;
  QStringList Parts{QFileInfo(Input).fileName()};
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
  Summary->setText(Parts.join(QStringLiteral("  ·  ")));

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
      auto *Item = new QTreeWidgetItem(Structure, {Table["name"].toString()});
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

void ObjectInspectorView::showPage(const QJsonObject &Report) {
  showSummary(Report);
  const auto Rows = Report["rows"].toArray();
  Total = Report["total"].toInteger();
  const QSignalBlocker Block(Table);
  Table->setRowCount(static_cast<int>(Rows.size()));
  for (qsizetype I = 0; I < Rows.size(); ++I) {
    const auto Row = Rows.at(I).toObject();
    const auto File = location(Row, "encoding", QStringLiteral("file"));
    const auto Target = location(Row, "target", QStringLiteral("file"));
    auto *Name = new QTableWidgetItem(Row["name"].toString());
    Name->setData(Qt::UserRole, Row);
    Table->setItem(I, 0, Name);
    Table->setItem(I, 1, new QTableWidgetItem(Row["value"].toString()));
    Table->setItem(
        I, 2,
        new QTableWidgetItem(formatLocation(File.isEmpty() ? Target : File)));
    const auto State = Row["status"].toString();
    Table->setItem(
        I, 3,
        new QTableWidgetItem(
            State == "ok"
                ? (Row["editable"].toBool() ? tr("Editable") : tr("Read-only"))
                : describeStatus(State)));
  }
  if (!Rows.isEmpty())
    Table->setCurrentCell(0, 0);
  auto Text = Rows.isEmpty() ? (Filter->text().isEmpty() ? tr("No items")
                                                         : tr("No results"))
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
  const auto *Item = Table->item(Table->currentRow(), 0);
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
  const auto Row = selection();
  auto Text = Row["description"].toString();
  for (const auto &V : Row["encoding"].toArray())
    Text += tr("\nField %1").arg(formatLocation(V.toObject()));
  for (const auto &V : Row["target"].toArray())
    Text += tr("\nTarget %1").arg(formatLocation(V.toObject()));
  if (const auto Order = Row["byte_order"].toString(); !Order.isEmpty())
    Text += tr("\nByte order: %1").arg(Order);
  if (const auto Bytes = Row["bytes"].toString(); !Bytes.isEmpty())
    Text += tr("\nRaw bytes: %1").arg(Bytes);
  if (Row["id"].isString())
    Text += tr("\nField ID: %1").arg(Row["id"].toString());
  // Replace the read-only text in place without resetting the editor layout.
  QTextCursor Cursor(FieldDetails->document());
  Cursor.select(QTextCursor::Document);
  Cursor.insertText(Text.trimmed());
  Cursor.movePosition(QTextCursor::Start);
  FieldDetails->setTextCursor(Cursor);
  updateActions();
}

void ObjectInspectorView::setupPlanMenu() {
  auto *Menu = new QMenu(PlanMenu);
  PlanMenu->setMenu(Menu);
  Stage =
      Menu->addAction(icon(QStringLiteral("rename")), tr("Stage field edit…"),
                      this, &ObjectInspectorView::stage);
  Stage->setObjectName(QStringLiteral("objectStageEdit"));
  Undo = Menu->addAction(icon(QStringLiteral("undo")), tr("Undo staged edit"),
                         this, [this] {
                           Plan["operations"] = History.at(--HistoryIndex);
                           invalidatePreview();
                           updateActions();
                         });
  Redo = Menu->addAction(icon(QStringLiteral("redo")), tr("Redo staged edit"),
                         this, [this] {
                           Plan["operations"] = History.at(++HistoryIndex);
                           invalidatePreview();
                           updateActions();
                         });
  Preview =
      Menu->addAction(icon(QStringLiteral("text_view")), tr("Preview plan"),
                      this, [this] { submitPlan(false); });
  Preview->setObjectName(QStringLiteral("objectPreviewPlan"));
  ApplyPlan =
      Menu->addAction(icon(QStringLiteral("file_produce")), tr("Export copy…"),
                      this, [this] { submitPlan(true); });
  ApplyPlan->setObjectName(QStringLiteral("objectExportCopy"));
  Menu->addSeparator();
  ImportPlan =
      Menu->addAction(icon(QStringLiteral("file_load")), tr("Import plan…"),
                      this, &ObjectInspectorView::importPlan);
  ImportPlan->setObjectName(QStringLiteral("objectImportPlan"));
  SavePlan = Menu->addAction(icon(QStringLiteral("save")), tr("Save plan…"),
                             this, &ObjectInspectorView::savePlan);
  SavePlan->setObjectName(QStringLiteral("objectSavePlan"));
  NewPlan = Menu->addAction(icon(QStringLiteral("function_create")),
                            tr("New edit plan…"), this,
                            &ObjectInspectorView::startPlan);
  Menu->addAction(icon(QStringLiteral("output_clear")), tr("Clear staged plan"),
                  this, [this] {
                    resetPlan();
                    updateActions();
                  });
}

bool ObjectInspectorView::matchesPlan() const {
  if (Plan.isEmpty() || PlanInput != Input)
    return false;
  const auto Selected = options();
  return Plan.value("slice") == Selected.value("slice") &&
         (!Selected.contains("contract") ||
          Plan.value("contract") == Selected.value("contract")) &&
         (!Selected.contains("hardfork") ||
          Plan.value("hardfork") == Selected.value("hardfork"));
}

void ObjectInspectorView::invalidatePreview() {
  FreshPreview = false;
  if (EditPreview)
    EditPreview->clear();
}

void ObjectInspectorView::resetPlan(QJsonObject Value) {
  Plan = std::move(Value);
  PlanInput = Plan.isEmpty() ? QString() : Input;
  History = {Plan.value("operations").toArray()};
  HistoryIndex = 0;
  invalidatePreview();
}

void ObjectInspectorView::stage() {
  const auto Row = selection();
  const auto Old = Row["bytes"].toString();
  const auto Location = location(Row, "encoding", QStringLiteral("file"));
  const auto Width = Location["size"].toString().toULongLong(nullptr, 0);
  if (!Width || Width > 4096) {
    Status->setText(
        tr("This field exceeds the structured editor's byte limit."));
    return;
  }
  if (quint64(Old.size()) == Width * 2) {
    stageBytes(Row, Old);
    return;
  }
  PendingField = Row;
  send(Reply::StageBytes, {{"action", "bytes"}, {"range", Location}});
}

void ObjectInspectorView::stageBytes(const QJsonObject &Row,
                                     const QString &Old) {
  if (Old.isEmpty())
    return;
  bool Accepted = false;
  const auto Value =
      QInputDialog::getText(
          this, tr("Stage field edit"),
          tr("New hexadecimal bytes for %1").arg(Row["name"].toString()),
          QLineEdit::Normal, Old, &Accepted)
          .trimmed();
  if (!Accepted)
    return;
  const QRegularExpression HexDigits(QStringLiteral("^[0-9a-fA-F]+$"));
  if (Value.size() != Old.size() || !HexDigits.match(Value).hasMatch()) {
    Status->setText(tr("Enter %1 hexadecimal byte pairs.").arg(Old.size() / 2));
    return;
  }
  const QJsonObject Edit{
      {"field", Row["id"]}, {"old_bytes", Old}, {"new_bytes", Value.toLower()}};
  if (!Plan.isEmpty()) {
    recordEdit(Edit);
    return;
  }
  PendingEdit = Edit;
  PlanOptions = {};
  auto Request = options();
  Request["action"] = "prepare";
  send(Reply::Prepare, Request);
}

void ObjectInspectorView::startPlan() {
  QJsonObject Overrides;
  if (ArtifactSummary["format"] == "model") {
    bool Accepted = false;
    const QStringList Choices{
        tr("Copy original bytes"), tr("Reconstruct and keep templates"),
        tr("Remove chat template"), tr("Replace chat template")};
    const auto Selected =
        QInputDialog::getItem(this, tr("New GGUF edit plan"), tr("Operation"),
                              Choices, 0, false, &Accepted);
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
            this, tr("Replace chat template"), tr("New template text"), {},
            &Accepted);
        if (!Accepted)
          return;
        Policy["template_text"] = Text;
      }
      Overrides = {{"mode", "gguf_reconstruction"}, {"policy", Policy}};
    }
  }
  if (ArtifactSummary["format"] == "web") {
    bool Accepted = false;
    const QStringList Passes{"constant_folding", "string_recovery",
                             "scope_renaming", "boolean_branches"};
    const auto Pass =
        QInputDialog::getItem(this, tr("New Web edit plan"), tr("Rewrite pass"),
                              Passes, 0, false, &Accepted);
    if (!Accepted)
      return;
    Overrides["pass"] = Pass;
  }
  PendingEdit = {};
  PlanOptions = std::move(Overrides);
  auto Request = options();
  Request["action"] = "prepare";
  send(Reply::Prepare, Request);
}

void ObjectInspectorView::changeOptions() {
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
  InputOptions = {};
  const auto Kind = Family.currentText();
  if (Kind != "auto")
    InputOptions["input_kind"] = Kind;
  for (const auto &[Key, Value] :
       {std::pair{"profile", Profile.text()},
        std::pair{"contract", Contract.text()},
        std::pair{"hardfork", Hardfork.text()},
        std::pair{"initializer", Initializer.text()}})
    if (!Value.isEmpty())
      InputOptions[Key] = Value;
  if (!Member.text().isEmpty()) {
    bool Number = false;
    const auto Index = Member.text().toInt(&Number);
    InputOptions["member"] =
        Number ? QJsonValue(Index) : QJsonValue(Member.text());
  }
  if (Kind == "raw") {
    InputOptions["mapping"] = QJsonObject{{"architecture", Architecture.text()},
                                          {"base", Base.text()}};
    auto Mapping = InputOptions["mapping"].toObject();
    if (!Offset.text().isEmpty())
      Mapping["file_offset"] = Offset.text();
    if (!Size.text().isEmpty())
      Mapping["size"] = Size.text();
    InputOptions["mapping"] = Mapping;
  }
  invalidatePreview();
  this->Offset = Total = 0;
  StructureHint->hide();
  Populating = true;
  Slices->clear();
  Slices->hide();
  Structure->clear();
  Table->setRowCount(0);
  Populating = false;
  inspect();
}

void ObjectInspectorView::recordEdit(const QJsonObject &Edit) {
  auto Edits = Plan.value("operations").toArray();
  for (qsizetype I = Edits.size(); I > 0; --I) {
    if (Edits.at(I - 1).toObject()["field"] == Edit["field"])
      Edits.removeAt(I - 1);
  }
  Edits.append(Edit);
  History.resize(HistoryIndex + 1);
  History.push_back(Edits);
  ++HistoryIndex;
  Plan["operations"] = Edits;
  invalidatePreview();
  Status->setText(tr("Staged %1 field edit(s).").arg(Edits.size()));
  updateActions();
}

void ObjectInspectorView::importPlan() {
  const auto Path = QFileDialog::getOpenFileName(
      this, tr("Import Object Edit Plan"), {}, tr("JSON files (*.json)"));
  if (Path.isEmpty())
    return;
  QFile File(Path);
  if (!File.open(QIODevice::ReadOnly)) {
    Status->setText(File.errorString());
    return;
  }
  auto Parsed = QJsonDocument::fromJson(File.readAll()).object();
  if (Parsed.value("status") == "ok" &&
      Parsed.value("schema_version").toInt() == 1 && !Parsed.contains("mode") &&
      Parsed.value("plan").isObject())
    Parsed = Parsed.value("plan").toObject();
  if (Parsed.value("schema_version").toInt() != 1 ||
      !Parsed.value("operations").isArray()) {
    Status->setText(tr("Expected a version 1 object edit plan."));
    return;
  }
  if (Parsed.contains("slice")) {
    const int Index = Slices->findData(Parsed.value("slice").toInt(-1));
    if (Index < 0) {
      Status->setText(tr("The plan names a missing slice."));
      return;
    }
    Slices->setCurrentIndex(Index);
  }
  resetPlan(Parsed);
  updateActions();
  submitPlan(false);
}

void ObjectInspectorView::savePlan() {
  const auto Path = QFileDialog::getSaveFileName(
      this, tr("Save Object Edit Plan"), {}, tr("JSON files (*.json)"), nullptr,
      QFileDialog::DontConfirmOverwrite);
  if (Path.isEmpty())
    return;
  QFile File(Path);
  if (!File.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
    Status->setText(File.errorString());
    return;
  }
  const auto Text = QJsonDocument(Plan).toJson();
  if (File.write(Text) != Text.size() || !File.flush()) {
    Status->setText(File.errorString());
    File.remove();
    return;
  }
  Status->setText(tr("Saved edit plan."));
}

void ObjectInspectorView::submitPlan(bool Apply) {
  if (!matchesPlan())
    return;
  auto Request = options();
  Request["plan"] = Plan;
  if (Apply) {
    const auto Destination = QFileDialog::getSaveFileName(
        this, tr("Export Edited Copy"), {}, {}, nullptr,
        QFileDialog::DontConfirmOverwrite);
    if (Destination.isEmpty())
      return;
    Request["action"] = "apply";
    Request["output"] = Destination;
  } else {
    invalidatePreview();
    Request["action"] = "preview";
  }
  send(Apply ? Reply::Apply : Reply::Preview, Request);
}

void ObjectInspectorView::showPreview(const QJsonObject &Report) {
  QStringList Lines;
  for (const auto &V : Report["changes"].toArray()) {
    const auto Edit = V.toObject();
    QStringList Change{Edit["field"].toString()};
    const auto Original = Edit["range"].toObject();
    const auto Revised = Edit["output_range"].toObject();
    if (!Original.isEmpty())
      Change << tr("Input range %1").arg(formatLocation(Original));
    if (!Revised.isEmpty())
      Change << tr("Output range %1").arg(formatLocation(Revised));
    const auto Before = Edit["before"].toString();
    const auto After = Edit["after"].toString();
    if (!Before.isEmpty() || !After.isEmpty())
      Change << QStringLiteral("%1 → %2").arg(Before, After);
    Lines << Change.join(QLatin1Char('\n'));
  }
  const auto Audit = Report["audit"].toObject();
  if (Audit.contains("input_bytes") && Audit.contains("output_bytes"))
    Lines << tr("Input %1 bytes · Output %2 bytes")
                 .arg(Audit["input_bytes"].toVariant().toString(),
                      Audit["output_bytes"].toVariant().toString());
  const auto AddRegions = [&](const QJsonArray &Ranges, const QString &Title) {
    if (Ranges.isEmpty())
      return;
    QStringList Group{Title};
    for (const auto &Value : Ranges) {
      const auto Range = Value.toObject();
      const auto At = Range["offset"].toVariant().toULongLong();
      const auto Width = Range["length"].toVariant().toULongLong();
      Group << QStringLiteral("file 0x%1 (+0x%2)")
                   .arg(QString::number(At, 16), QString::number(Width, 16));
    }
    Lines << Group.join(QLatin1Char('\n'));
  };
  AddRegions(Audit["input_unreferenced_ranges"].toArray(),
             tr("Unreferenced input ranges omitted during reconstruction"));
  AddRegions(Audit["output_zero_padding"].toArray(), tr("Output zero padding"));
  if (Audit.contains("tensor_count") && Report["published"].toBool())
    Lines << tr("Verified tensor payloads %1")
                 .arg(Audit["tensor_count"].toVariant().toString());
  if (Lines.isEmpty())
    Lines << tr("No bytes change.");
  if (const auto Impact = Report["signature_impact"].toString();
      !Impact.isEmpty())
    Lines << tr("Signature impact %1").arg(Impact);
  if (const auto Warning = Report["cleanup_warning"].toString();
      !Warning.isEmpty())
    Lines << Warning;
  EditPreview->setPlainText(Lines.join(QStringLiteral("\n\n")));
  Details->setCurrentWidget(EditPreview);
  Status->setText(Report["published"].toBool()
                      ? tr("Exported a validated copy.")
                      : tr("Preview ready."));
}

void ObjectInspectorView::updateActions() {
  const bool Idle = Active.isEmpty();
  const auto Row = selection();
  const bool Bound = matchesPlan();
  const bool HasInput = Ready && !Input.isEmpty();
  Stage->setEnabled(HasInput && Idle && Row["editable"].toBool() &&
                    (Plan.isEmpty() || Bound));
  Preview->setEnabled(HasInput && Idle && Bound);
  ApplyPlan->setEnabled(HasInput && Idle && Bound && FreshPreview);
  ImportPlan->setEnabled(HasInput && Idle);
  SavePlan->setEnabled(Idle && !Plan.isEmpty());
  NewPlan->setEnabled(Idle && HasInput && !ArtifactSummary.isEmpty());
  Undo->setEnabled(Idle && HistoryIndex > 0);
  Redo->setEnabled(Idle && HistoryIndex + 1 < History.size());
  Cancel->setEnabled(!Idle);
  // A page request clears the rows before the new count arrives. Keep the
  // buttons in place, disabled, until we know whether the list still pages.
  const bool HasTable = HasInput && Structure->currentItem();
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
