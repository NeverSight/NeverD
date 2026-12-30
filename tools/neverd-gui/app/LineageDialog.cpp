//===- LineageDialog.cpp - Evidence-preserving version review -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Native paged views keep source evidence, uncertain associations and manual
/// assessments distinct. Navigation never creates new engine conclusions.
//===----------------------------------------------------------------------===//

#include "LineageDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "ComparisonModel.h"
#include "DiagnosticText.h"
#include "DialogReturnKey.h"
#include "ElidedLabel.h"
#include "FlowLayout.h"
#include "IconLabel.h"
#include "Icons.h"
#include "LineageGraph.h"
#include "LineagePageView.h"
#include "LineageReleaseView.h"
#include "ModelessDialog.h"
#include "ScreenRoom.h"
#include "ShrinkableRow.h"
#include "SingleLineText.h"
#include "Theme.h"
#include "WorkbenchStyle.h"
#include "WrappingDialog.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <limits>
#include <tuple>
#include <utility>

namespace neverd::gui {
namespace {
namespace limits = ::neverd::limits::gui;
QLabel *label(const QString &Text, QWidget *Parent) {
  auto *L = new QLabel(Text, Parent);
  L->setTextFormat(Qt::PlainText);
  L->setWordWrap(true);
  return L;
}
QPushButton *button(const QString &Text, const char *Name, QWidget *Parent) {
  auto *B = new QPushButton(Text, Parent);
  B->setObjectName(Name);
  B->setAutoDefault(false);
  return B;
}
LineagePageView *page(LineageSession &Session, const QStringList &Titles,
                      const QStringList &Keys, const char *Name,
                      QWidget *Parent,
                      std::initializer_list<int> TextColumns = {}) {
  auto *P = new LineagePageView(Session, Titles, Keys, Parent, TextColumns);
  P->setObjectName(Name);
  P->table()->setObjectName(QString::fromLatin1(Name) + "Table");
  P->table()->setAccessibleName(Titles.join(", "));
  P->table()->setShowGrid(false);
  return P;
}
// A resizable scroll area uses the wrapping root's preferred height for its
// scrollbar threshold. The tables already scroll: reserve the true minimum
// of the current layout, not the preferred height of all their contents.
class DockedPanes final : public QSplitter {
public:
  using QSplitter::QSplitter;
  QSize sizeHint() const override {
    auto Hint = QSplitter::sizeHint();
    Hint.setHeight(minimumSizeHint().height());
    return Hint;
  }
};

// Size the embedded tabs for the page being read, not for hidden stacked
// pages such as the release editor.
class LineageTabs final : public QTabWidget {
public:
  using QTabWidget::QTabWidget;
  QSize minimumSizeHint() const override {
    if (!currentWidget())
      return QTabWidget::minimumSizeHint();
    auto Size = currentWidget()->minimumSizeHint();
    Size.rheight() += tabBar()->sizeHint().height();
    Size.setWidth(std::max(Size.width(), tabBar()->minimumSizeHint().width()));
    return Size;
  }
  int heightForWidth(int Width) const override {
    if (!currentWidget() || !currentWidget()->hasHeightForWidth())
      return minimumSizeHint().height();
    return tabBar()->sizeHint().height() +
           currentWidget()->heightForWidth(Width);
  }
};

// Preserve full identifiers for accessibility, tooltips and Copy. Bound
// only the painted copy so wide panes do not become walls of hash digits.
QString shortDigest(const QString &Text, const QFontMetrics &Metrics) {
  const auto Width = Metrics.horizontalAdvance(
      QString(2 * limits::kLineageDigestDisplayCharacters, '0') +
      QChar(0x2026));
  return Metrics.elidedText(Text, Qt::ElideMiddle, Width);
}

class SnapshotValue final : public QStyledItemDelegate {
public:
  using QStyledItemDelegate::QStyledItemDelegate;
  static constexpr int DigestRole = Qt::UserRole + 1;

  QSize sizeHint(const QStyleOptionViewItem &Option,
                 const QModelIndex &Index) const override {
    auto Size = QStyledItemDelegate::sizeHint(Option, Index);
    // Leave a gutter after the longest field or its difference marker.
    if (!Index.column())
      Size.rwidth() += limits::kPaneGutter / 2;
    return Size;
  }

private:
  void initStyleOption(QStyleOptionViewItem *Option,
                       const QModelIndex &Index) const override {
    QStyledItemDelegate::initStyleOption(Option, Index);
    if (Index.data(DigestRole).toBool())
      Option->text = shortDigest(Option->text, Option->fontMetrics);
  }
};
} // namespace

// A saved report, not the relative positions of two lists, defines both
// sides of a comparison. The two views always describe the same match.
class LineageDialog::PairView final : public QWidget {
  struct Side {
    QString Key;
    IconLabel *File;
    ElidedLabel *Name, *Description;
    QToolButton *Browse, *Trace;
    QTableWidget *Fields;
    QJsonObject Snapshot, Function;
    qint64 FirstNode = -1;
  };
  LineageDialog &Dialog;
  QComboBox *Reports;
  QSpinBox *Match;
  QToolButton *Inspect, *Export, *Refresh, *Differences;
  ElidedLabel *Summary, *Changes;
  QSplitter *Sides = nullptr;
  Side Primary, Secondary;
  QJsonObject Report, Edge;
  QObject *Request = nullptr;
  qint64 FirstEdge = -1;
  bool Failed = false;

  QToolButton *tool(QWidget *Parent, const char *Icon, const QString &Title) {
    auto *Button = makeRowTool(Parent, toolIcon(Icon));
    Button->setToolTip(Title);
    Button->setAccessibleName(Title);
    return Button;
  }

  void addSide(Side &Pane, bool Left) {
    Pane.Key = Left ? "primary" : "secondary";
    const auto Title =
        Left ? LineageDialog::tr("Primary") : LineageDialog::tr("Secondary");
    auto *Body = new QWidget(Sides);
    Body->setLayoutDirection(layoutDirection());
    auto *Layout = new QVBoxLayout(Body);
    Layout->setContentsMargins(0, 0, 0, 0);
    Layout->setSpacing(4);
    auto *Heading = new QHBoxLayout;
    Pane.File = new IconLabel(icon("file"), Body);
    Heading->addWidget(Pane.File);
    auto *Role = new QLabel(Title, Body);
    Role->setProperty("comparisonSide", Pane.Key);
    Heading->addWidget(Role);
    Pane.Name = new ElidedLabel(Body);
    auto NameFont = Pane.Name->font();
    NameFont.setWeight(QFont::DemiBold);
    Pane.Name->setFont(NameFont);
    Heading->addWidget(Pane.Name, 1);
    Pane.Browse =
        tool(Body, "functions", Title + " · " + LineageDialog::tr("Functions"));
    Pane.Trace =
        tool(Body, "xrefs", Title + " · " + LineageDialog::tr("Trace"));
    Pane.Trace->setObjectName(Left ? "lineagePrimaryTrace"
                                   : "lineageSecondaryTrace");
    Heading->addWidget(Pane.Browse);
    Heading->addWidget(Pane.Trace);
    Layout->addLayout(Heading);
    Pane.Description = new ElidedLabel(Body);
    Pane.Description->setProperty("statusLine", true);
    Layout->addWidget(Pane.Description);
    auto *Table = Pane.Fields = new QTableWidget(Body);
    Table->setObjectName(Left ? "lineagePrimarySnapshot"
                              : "lineageSecondarySnapshot");
    Table->setShowGrid(false);
    Table->setWordWrap(false);
    Table->setTextElideMode(Qt::ElideMiddle);
    Table->setAlternatingRowColors(true);
    Table->setSelectionBehavior(QAbstractItemView::SelectRows);
    Table->setSelectionMode(QAbstractItemView::SingleSelection);
    Table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    Table->setColumnCount(2);
    Table->setItemDelegate(new SnapshotValue(Table));
    Table->horizontalHeader()->hide();
    Table->horizontalHeader()->setSectionResizeMode(
        0, QHeaderView::ResizeToContents);
    Table->horizontalHeader()->setStretchLastSection(true);
    Table->verticalHeader()->hide();
    Table->verticalHeader()->setSectionResizeMode(
        QHeaderView::ResizeToContents);
    Layout->addWidget(Table, 1);
    connect(Pane.Browse, &QToolButton::clicked, this, [this, &Pane] {
      Dialog.navigateToVersion(Report[Pane.Key + "_version"].toString());
    });
    connect(Pane.Trace, &QToolButton::clicked, this,
            [this, &Pane] { Dialog.trace(Pane.Function); });
    auto *Copy = new QAction(icon("copy"),
                             LineagePageView::tr("Copy full value"), Table);
    Copy->setShortcut(QKeySequence::Copy);
    Copy->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    Table->addAction(Copy);
    Table->setContextMenuPolicy(Qt::ActionsContextMenu);
    connect(Copy, &QAction::triggered, Table, [Table] {
      if (const auto *Item = Table->item(Table->currentRow(), 1))
        QApplication::clipboard()->setText(Item->data(Qt::UserRole).toString());
    });
    connect(Table, &QTableWidget::currentCellChanged, this,
            [this, Table](int Row) {
              auto *Other =
                  Table == Primary.Fields ? Secondary.Fields : Primary.Fields;
              if (Row >= 0 && Row != Other->currentRow())
                Other->setCurrentCell(Row, 1);
            });
  }

public:
  explicit PairView(LineageDialog &D) : QWidget(D.Tabs), Dialog(D) {
    setObjectName("lineagePair");
    auto *Layout = new QVBoxLayout(this);
    Layout->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
    auto *SourceLine = new QHBoxLayout;
    SourceLine->addWidget(new IconLabel(icon("lineage"), this));
    Reports = new QComboBox(this);
    setFocusProxy(Reports);
    Reports->setObjectName("lineagePairReport");
    Reports->setAccessibleName(LineageDialog::tr("Source report"));
    Reports->setSizeAdjustPolicy(
        QComboBox::AdjustToMinimumContentsLengthWithIcon);
    Reports->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    SourceLine->addWidget(Reports, 3);
    Summary = new ElidedLabel(this);
    Summary->setProperty("statusLine", true);
    SourceLine->addWidget(Summary, 2);
    Inspect = tool(this, "view_details",
                   LineageDialog::tr("Original comparison evidence"));
    Inspect->setObjectName("lineagePairEvidence");
    Export = tool(this, "file_produce", Dialog.Export->text());
    SourceLine->addWidget(Inspect);
    SourceLine->addWidget(Export);
    Layout->addLayout(SourceLine);
    auto *MatchLine = new QHBoxLayout;
    Match = new QSpinBox(this);
    Match->setObjectName("lineagePairMatch");
    Match->setAccessibleName(LineagePageView::tr("Match"));
    Match->setPrefix(LineagePageView::tr("Match") + ' ');
    Match->setKeyboardTracking(false);
    MatchLine->addWidget(Match);
    Changes = new ElidedLabel(this, Qt::ElideRight);
    Changes->setObjectName("lineagePairChanges");
    MatchLine->addWidget(Changes, 1);
    Differences = tool(this, "filter", LineageDialog::tr("Differences only"));
    Differences->setObjectName("lineagePairDifferences");
    Differences->setCheckable(true);
    Differences->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    MatchLine->addWidget(Differences);
    connect(Differences, &QToolButton::toggled, this, [this] { filterRows(); });
    Refresh = tool(this, "refresh", LineagePageView::tr("Refresh page"));
    MatchLine->addWidget(Refresh);
    Layout->addLayout(MatchLine);
    Sides = new QSplitter(this);
    Sides->setObjectName("lineagePairSides");
    // As in Binary comparison, keep the report's primary input on the
    // left even when both panes' own controls are mirrored.
    Sides->setLayoutDirection(Qt::LeftToRight);
    Sides->setHandleWidth(limits::kPaneGutter);
    Sides->setChildrenCollapsible(false);
    addSide(Primary, true);
    addSide(Secondary, false);
    balance();
    Layout->addWidget(Sides, 1);
    for (auto *Table : {Primary.Fields, Secondary.Fields}) {
      auto *Other = Table == Primary.Fields ? Secondary.Fields : Primary.Fields;
      connect(Table->verticalScrollBar(), &QScrollBar::valueChanged,
              Other->verticalScrollBar(), &QScrollBar::setValue);
    }
    connect(Inspect, &QToolButton::clicked, Dialog.Inspect,
            &QPushButton::click);
    connect(Export, &QToolButton::clicked, Dialog.Export, &QPushButton::click);
    connect(Refresh, &QToolButton::clicked, this, [this] { loadMatch(); });
    connect(Match, &QSpinBox::valueChanged, this, [this] { loadMatch(); });
    connect(Reports, &QComboBox::currentIndexChanged, this, [this](int Index) {
      auto *Table = Dialog.Sources->table();
      if (Index >= Dialog.Sources->rows().size()) {
        // More reports are available in the graph's existing paged list.
        Reports->setCurrentIndex(Table->currentIndex().row());
        Dialog.Tabs->setCurrentWidget(Dialog.SourcesPane);
        Table->setFocus(Qt::TabFocusReason);
      } else if (Index >= 0)
        Table->setCurrentIndex(Table->model()->index(Index, 0));
    });
    connect(Dialog.Sources, &LineagePageView::selectionChanged, this,
            [this](const QJsonObject &Row) {
              if (!Row.isEmpty() && Dialog.Tabs->currentWidget() == this)
                selectReport();
            });
    connect(
        Dialog.Sources, &LineagePageView::pageChanged, this,
        [this](const QJsonArray &Rows) {
          Dialog.Tabs->setTabVisible(0, !Rows.isEmpty());
          const QSignalBlocker Lock(Reports);
          Reports->clear();
          for (const auto &Entry : Rows) {
            const auto Row = Entry.toObject();
            const auto ID = Row["id"].toString();
            Reports->addItem(
                ID.left(limits::kLineageDigestDisplayCharacters) + "  ·  " +
                    singleLineDisplayText(Row["primary_label"].toString()) +
                    "  /  " +
                    singleLineDisplayText(Row["secondary_label"].toString()),
                ID);
          }
          if (Rows.size() < Dialog.Session.summary()["reports"].toInteger())
            Reports->addItem(icon("graph"),
                             LineageDialog::tr("Graph / sources"));
          Reports->setCurrentIndex(
              Dialog.Sources->table()->currentIndex().row());
          if (Dialog.Tabs->currentWidget() == this)
            selectReport();
        });
    connect(&Theme::instance(), &Theme::changed, this, [this] {
      if (Primary.Fields->rowCount())
        render();
    });
    reset();
  }

  void reset() {
    delete std::exchange(Request, nullptr);
    Report = {};
    Edge = {};
    const QSignalBlocker Lock(Reports);
    Reports->clear();
    Reports->setToolTip({});
    Match->hide();
    Differences->hide();
    Differences->setChecked(false);
    Refresh->hide();
    Summary->setFullText({});
    Changes->setFullText({});
    for (auto *Pane : {&Primary, &Secondary}) {
      Pane->Fields->setRowCount(0);
      Pane->Fields->setAccessibleName({});
      Pane->Name->setFullText({});
      Pane->Description->setFullText({});
      Pane->Snapshot = {};
      Pane->Function = {};
    }
    setEnabled(false);
  }

  void selectReport() {
    const auto Row = Dialog.Sources->selected();
    if (Row.isEmpty())
      return;
    const int Index = Dialog.Sources->table()->currentIndex().row();
    const QSignalBlocker Lock(Reports);
    Reports->setCurrentIndex(Index);
    if (Report == Row)
      return;
    Report = Row;
    setEnabled(true);
    const auto ID = Row["id"].toString();
    Reports->setToolTip(LineageDialog::tr("Source report") + ": " + ID);
    const auto State =
        Dialog.Sources->table()->model()->index(Index, 3).data().toString();
    QStringList Stats{State};
    if (Row["incomplete"].toBool())
      Stats << ComparisonModel::tr("Incomplete");
    for (const auto &[Name, Key] :
         {std::pair{LineageDialog::tr("Matches"), "matches"},
          std::pair{LineageDialog::tr("Ambiguous candidates"), "ambiguities"},
          std::pair{LineageDialog::tr("Warnings"), "warnings"},
          std::pair{LineageDialog::tr("Assessments"), "reviews"}})
      if (Row[Key].toInteger() || QByteArray(Key) == "matches")
        Stats << Name + ": " + QLocale().toString(Row[Key].toInteger());
    Summary->setFullText(Stats.join("  ·  "));
    FirstEdge = -1;
    if (Dialog.Sources->offset() == 0) {
      FirstEdge = 0;
      for (int I = 0; I < Index; ++I)
        FirstEdge +=
            Dialog.Sources->rows().at(I).toObject()["matches"].toInteger();
    }
    for (auto *Pane : {&Primary, &Secondary}) {
      Pane->Snapshot = {};
      Pane->FirstNode = -1;
      const auto Name = Row[Pane->Key + "_label"].toString();
      Pane->Name->setFullText(Name);
      Pane->Fields->setAccessibleName(
          (Pane == &Primary ? LineageDialog::tr("Primary snapshot")
                            : LineageDialog::tr("Secondary snapshot")) +
          ": " + Name);
      Pane->File->setIcon(fileIconForName(QFileInfo(Name)));
      Pane->Description->setFullText({});
    }
    const int Count = Row["matches"].toInt();
    const QSignalBlocker Block(Match);
    Match->setVisible(Count > 0);
    Match->setRange(1, std::max(1, Count));
    Match->setValue(1);
    Match->setSuffix(" / " + QString::number(Count));
    loadMatch();
  }

  void controls() {
    Inspect->setEnabled(Dialog.Inspect->isEnabled());
    Export->setEnabled(Dialog.Export->isEnabled());
    Refresh->setEnabled(Dialog.Session.ready() && !Dialog.Session.busy());
  }

protected:
  void changeEvent(QEvent *Event) override {
    QWidget::changeEvent(Event);
    if (Event->type() == QEvent::LayoutDirectionChange && Sides)
      for (int I = 0; I < Sides->count(); ++I)
        Sides->widget(I)->setLayoutDirection(layoutDirection());
  }

  void resizeEvent(QResizeEvent *Event) override {
    QWidget::resizeEvent(Event);
    const auto Orientation =
        width() < limits::kLineageMinimumWidth ? Qt::Vertical : Qt::Horizontal;
    if (Sides->orientation() != Orientation) {
      Sides->setOrientation(Orientation);
      balance();
    }
  }

private:
  void balance() {
    // Tiny sizes are clamped to the two different translated heading
    // widths. Use equal weights above both minima; keep subsequent drags.
    Sides->setSizes(
        {limits::kLineageInitialWidth, limits::kLineageInitialWidth});
  }

  // The worker publishes snapshots in ID order, edges in (report ID, match)
  // order, and each snapshot's functions in node order. Use a known offset
  // from the visible pages when possible; otherwise seek a single row per
  // step. Never fetch the intervening pages or join by display name.
  using Compare = std::function<int(const QJsonObject &)>;
  using Found = std::function<void(const QJsonObject &)>;
  void seek(QJsonObject Query, qint64 Begin, qint64 End, qint64 Hint,
            Compare Order, Found Done) {
    if (Begin >= End) {
      fail(LineageDialog::tr("The saved pair could not be located."));
      return;
    }
    const auto Offset =
        Hint >= Begin && Hint < End ? Hint : Begin + (End - Begin) / 2;
    Query["revision"] = Dialog.Session.revision();
    Query["offset"] = Offset;
    Query["limit"] = 1;
    Dialog.Session.request(
        "lineage_query", {{"query", Query}}, Request,
        [this, Query, Begin, End, Offset, Order,
         Done](const QJsonObject &Reply) {
          if (Failed || Query["revision"] != Dialog.Session.revision())
            return;
          if (Reply["status"] != QJsonValue("ok")) {
            fail(workerFailureText(Reply));
            return;
          }
          const auto Page = Reply["payload"].toObject();
          const auto Items = Page["items"].toArray();
          if (Page["revision"] != Query["revision"] || Items.isEmpty()) {
            fail(LineageDialog::tr("The saved pair could not be located."));
            return;
          }
          const auto Row = Items.first().toObject();
          const auto Position = Order(Row);
          if (!Position)
            Done(Row);
          else
            seek(Query, Position < 0 ? Offset + 1 : Begin,
                 Position < 0 ? End : Offset, -1, Order, Done);
        });
  }

  void fail(const QString &Message) {
    Failed = true;
    Changes->setFullText(Message);
    setStatusTone(*Changes, "error");
    Refresh->show();
  }

  void loadMatch() {
    // Pending replies belong to the old selection. Detach them even if the
    // user returns to the same report before they arrive.
    delete Request;
    Request = new QObject(this);
    Edge = {};
    Failed = false;
    Differences->hide();
    Refresh->hide();
    setStatusTone(*Changes, {});
    Changes->setFullText({});
    for (auto *Pane : {&Primary, &Secondary}) {
      Pane->Function = {};
      Pane->Trace->setEnabled(false);
      Pane->Fields->setRowCount(0);
      if (!Pane->Snapshot.isEmpty())
        continue;
      const auto ID = Report[Pane->Key + "_version"].toString();
      qint64 First = 0;
      for (const auto &Entry : Dialog.Versions->rows()) {
        const auto Row = Entry.toObject();
        if (Row["id"] == ID) {
          Pane->Snapshot = Row;
          if (!Dialog.Versions->offset())
            Pane->FirstNode = First;
          break;
        }
        First += Row["functions"].toInteger();
      }
      if (Pane->Snapshot.isEmpty())
        seek(
            {{"kind", "versions"}}, 0,
            Dialog.Session.summary()["versions"].toInteger(), -1,
            [ID](const QJsonObject &Row) {
              return Row["id"].toString().compare(ID);
            },
            [this, Pane](const QJsonObject &Row) {
              Pane->Snapshot = Row;
              resolve();
            });
    }
    if (!Report["matches"].toInteger()) {
      resolve();
      return;
    }
    const auto ID = Report["id"].toString();
    const auto Index = Match->value() - 1;
    seek(
        {{"kind", "edges"}}, 0, Dialog.Session.summary()["edges"].toInteger(),
        FirstEdge < 0 ? -1 : FirstEdge + Index,
        [ID, Index](const QJsonObject &Row) {
          const int Order = Row["report"].toString().compare(ID);
          if (Order)
            return Order;
          const auto Saved = Row["match"].toInteger(-1);
          return Saved == Index ? 0 : Saved < Index ? -1 : 1;
        },
        [this](const QJsonObject &Row) {
          Edge = Row;
          FirstEdge = Row["edge"].toInteger() - Row["match"].toInteger();
          resolve();
        });
  }

  void resolve() {
    if (Primary.Snapshot.isEmpty() || Secondary.Snapshot.isEmpty())
      return;
    if (!Report["matches"].toInteger()) {
      render();
      return;
    }
    if (Edge.isEmpty())
      return;
    for (auto *Pane : {&Primary, &Secondary}) {
      const auto ID = Pane->Snapshot["id"].toString();
      const auto Node = Edge[Pane->Key].toInteger(-1);
      seek(
          {{"kind", "functions"}, {"version", ID}}, 0,
          Pane->Snapshot["functions"].toInteger(),
          Pane->FirstNode < 0 ? -1 : Node - Pane->FirstNode,
          [ID, Node](const QJsonObject &Row) {
            const auto Saved = Row["node"].toInteger(-1);
            return Saved == Node && Row["version"] == ID ? 0
                   : Saved < Node                        ? -1
                                                         : 1;
          },
          [this, Pane](const QJsonObject &Row) {
            Pane->Function = Row;
            if (!Primary.Function.isEmpty() && !Secondary.Function.isEmpty())
              render();
          });
    }
  }

  void render() {
    QStringList Evidence;
    if (Edge.isEmpty())
      Evidence << LineageDialog::tr("No matches in this report.");
    else {
      Evidence << ComparisonModel::changeStateText(
          Edge["change_state"].toString());
      QStringList Flags;
      for (const auto &Item : Edge["changes"].toArray())
        Flags << ComparisonModel::changeKindText(Item.toString());
      if (!Flags.isEmpty())
        Evidence << Flags.join(LineageDialog::tr(", "));
      const auto Field = ComparisonModel::tr("%1: %2");
      Evidence << Field.arg(
          LineageDialog::tr("Method"),
          ComparisonModel::matchStepText(Edge["step"].toString()));
      if (Edge["measured"].toBool()) {
        Evidence << Field.arg(ComparisonModel::tr("Similarity"),
                              QLocale().toString(Edge["similarity"].toDouble(),
                                                 'g', 4))
                 << Field.arg(ComparisonModel::tr("Confidence"),
                              QLocale().toString(Edge["confidence"].toDouble(),
                                                 'g', 4));
      }
    }
    Changes->setFullText(Evidence.join("   ·   "));
    const auto &Theme = Theme::instance();
    for (auto *Pane : {&Primary, &Secondary}) {
      const auto &V = Pane->Snapshot;
      const auto &F = Pane->Function;
      Pane->Trace->setEnabled(!F.isEmpty());
      QStringList Format;
      for (const auto *Key : {"format", "architecture", "abi"})
        if (!V[Key].toString().isEmpty())
          Format << V[Key].toString();
      Format << V["id"].toString().left(
          limits::kLineageDigestDisplayCharacters);
      Pane->Description->setFullText(Format.join("   ·   "));
      auto *Table = Pane->Fields;
      int Row = 0;
      const auto Add = [&](const QString &Title, const QString &Value,
                           bool Address = false) {
        if (Row >= Table->rowCount())
          Table->insertRow(Row);
        auto *Key = new QTableWidgetItem(Title);
        Key->setForeground(Theme.chrome("SecondaryText"));
        auto *Cell = new QTableWidgetItem(Value.isEmpty()
                                              ? QStringLiteral("—")
                                              : singleLineDisplayText(Value));
        Cell->setData(Qt::UserRole, Value);
        Cell->setToolTip(Value);
        if (Address)
          Cell->setForeground(Theme.color(ColorRole::HexAddress));
        Table->setItem(Row, 0, Key);
        Table->setItem(Row++, 1, Cell);
        return Cell;
      };
      if (!F.isEmpty()) {
        const auto Name = F["name"].toString();
        Add(LineageDialog::tr("Function"),
            Name.isEmpty() ? F["address"].toString() : Name);
        Add(LineageDialog::tr("Address"), F["address"].toString(), true);
        for (const auto &[Title, Key] :
             {std::pair{LineageDialog::tr("Size"), "size"},
              std::pair{ComparisonModel::tr("Blocks"), "blocks"},
              std::pair{LineageDialog::tr("Instructions"), "instructions"}})
          Add(Title, QLocale().toString(F[Key].toInteger()));
      }
      Add(LineageDialog::tr("Function count"),
          QLocale().toString(V["functions"].toInteger()));
      Add(LineageDialog::tr("Branch"), V["branch"].toString());
      for (auto *Cell : {Add(LineageDialog::tr("Snapshot"), V["id"].toString()),
                         Add("SHA-256", V["sha256"].toString()),
                         Add(LineageDialog::tr("Analysis revision"),
                             V["analysis_revision"].toString())})
        Cell->setData(SnapshotValue::DigestRole, true);
      Add(LineageDialog::tr("Path"), V["input_path"].toString());
    }

    // Compare the same full values that Copy uses, not the shortened
    // digests painted by SnapshotValue. These are field differences,
    // independent of the report's classification of a function.
    int Count = 0;
    for (int Row = 0; Row < Primary.Fields->rowCount(); ++Row) {
      if (Primary.Fields->item(Row, 1)->data(Qt::UserRole) ==
          Secondary.Fields->item(Row, 1)->data(Qt::UserRole))
        continue;
      ++Count;
      for (auto *Pane : {&Primary, &Secondary}) {
        auto *Key = Pane->Fields->item(Row, 0);
        Key->setData(Qt::UserRole, true);
        Key->setText(Key->text() + "  ≠");
        Key->setForeground(
            Theme.chrome(Pane == &Primary ? "IconNavigation" : "IconList"));
      }
    }
    Differences->setText(LineageDialog::tr("Differences only") +
                         QStringLiteral("  ·  ") + QLocale().toString(Count));
    Differences->setEnabled(Count != 0);
    Differences->show();
    filterRows();
  }

  void filterRows() {
    const bool Filter = Differences->isChecked() && Differences->isEnabled();
    int First = -1;
    for (int Row = 0; Row < Primary.Fields->rowCount(); ++Row) {
      const bool Hide =
          Filter && !Primary.Fields->item(Row, 0)->data(Qt::UserRole).toBool();
      if (!Hide && First < 0)
        First = Row;
      for (auto *Table : {Primary.Fields, Secondary.Fields})
        Table->setRowHidden(Row, Hide);
    }
    const int Current = Primary.Fields->currentRow();
    if (Filter && First >= 0 &&
        (Current < 0 || Primary.Fields->isRowHidden(Current)))
      Primary.Fields->setCurrentCell(First, 1);
  }
};

LineageDialog::LineageDialog(const QString &Worker, QWidget *Parent,
                             ToolPlacement Placement)
    : WorkbenchTool(Parent, Placement), Session(Worker, this) {
  setObjectName("versionComparisonGraph");
  setWindowTitle(tr("Version comparison graph"));
  setWindowIcon(icon("lineage"));
  if (!embedded()) {
    setSizeGripEnabled(true);
    resize(limits::kLineageInitialWidth, limits::kLineageInitialHeight);
    setMinimumSize(limits::kLineageMinimumWidth, limits::kLineageMinimumHeight);
    const auto Geometry = QSettings().value("lineage/geometry").toByteArray();
    const bool Restored = !Geometry.isEmpty() && restoreGeometry(Geometry);
    if (screen()) {
      const QSize Available = screen()->availableGeometry().size();
      resize(Restored ? size().boundedTo(Available)
                      : fitToScreen(size(), Available));
    }
  }
  auto *Root = new QVBoxLayout(this);
  if (embedded()) {
    Root->setContentsMargins(
        ::neverd::limits::gui_config::kChooserViewCommandRowMargins);
    Root->setSpacing(4);
  }
  auto *Actions = new FlowLayout;
  Add = button(tr("&Add comparisons…"), "lineageAdd", this);
  Open = button(tr("&Open graph…"), "lineageOpen", this);
  Save = button(tr("&Save graph…"), "lineageSave", this);
  OptionsButton = button(tr("Resource settings…"), "lineageOptions", this);
  Cancel = button(tr("Cancel"), "lineageCancel", this);
  styleCommandButton(*Open, toolIcon("lineage"));
  styleCommandButton(*Save, toolIcon("save"));
  styleCommandButton(*OptionsButton, toolIcon("options"));
  styleCommandButton(*Cancel, "cancel");
  for (auto *B : {Add, Open, Save, OptionsButton, Cancel})
    Actions->addWidget(B);
  Root->addLayout(Actions);
  Summary =
      label(tr("Add saved comparisons between releases to trace functions, "
               "inspect conflicting paths and review the original evidence."),
            this);
  Summary->setObjectName("lineageSummary");
  Root->addWidget(Summary);
  auto *Scope = label(tr("Associations come from saved reports. Release order "
                         "and patch presence are not inferred."),
                      this);
  // Retain the wrapping label's height-for-width policy. A dock status
  // line's ignored width reserved several lines even for one short sentence.
  Scope->setProperty("statusLine", true);
  Root->addWidget(Scope);
  Panes = embedded() ? new DockedPanes(this) : new QSplitter(this);
  Panes->setObjectName("lineagePanes");
  Panes->setChildrenCollapsible(false);
  // The gutter keeps both panes' controls off the line between them; a
  // margin of the pane's own set its list in from the commands above it,
  // and the hairline alone had the pages' tabs standing on it.
  Panes->setHandleWidth(limits::kPaneGutter);
  // Qt's right-to-left splitter geometry can place its first pane one pixel
  // beyond its own edge, which then cuts a control that reaches the pane's.
  Panes->setContentsMargins(0, 0, 1, 0);
  Root->addWidget(Panes, 1);
  auto *Left = new QWidget(Panes);
  auto *LeftLayout = new QVBoxLayout(Left);
  LeftLayout->setContentsMargins(0, 0, 0, 0);
  LeftLayout->addWidget(label(tr("Analyzed snapshots"), Left));
  Versions =
      page(Session, {tr("Label"), tr("Branch"), tr("Functions")},
           {"label", "branch", "functions"}, "lineageVersions", Left, {0, 1});
  // Let the two labels share even a narrow rail without locking
  // either divider in Stretch mode.
  auto *Snapshots = Versions->table()->horizontalHeader();
  Snapshots->setDefaultSectionSize(
      std::max(Snapshots->sectionSizeHint(0), Snapshots->sectionSizeHint(1)));
  Snapshots->resizeSection(2,
                           std::max(Snapshots->sectionSizeHint(2),
                                    Snapshots->fontMetrics().horizontalAdvance(
                                        QStringLiteral("00000")) +
                                        Snapshots->fontMetrics().height()));
  LeftLayout->addWidget(Versions, 1);
  // The command under a list spans it, as the list's foot: at its own width
  // it left the pane looking empty, and the user asked for this back.
  Rename = button(tr("Edit &label / branch…"), "lineageMetadata", Left);
  styleCommandButton(*Rename, toolIcon("rename"));
  LeftLayout->addWidget(Rename);
  Tabs = embedded() ? new LineageTabs(Panes) : new QTabWidget(Panes);
  Tabs->setObjectName("lineageTabs");
  if (embedded())
    Tabs->setUsesScrollButtons(true);
  FunctionPane = new QWidget(Tabs);
  auto *FL = new QVBoxLayout(FunctionPane);
  FL->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
  FunctionTitle = new ElidedLabel(FunctionPane);
  FunctionTitle->setFullText(
      tr("Select a snapshot to browse all retained functions."));
  FL->addWidget(FunctionTitle);
  Search = makeFilterEdit(FunctionPane);
  Search->setObjectName("lineageSearch");
  Search->setPlaceholderText(tr("Find a function by name or address"));
  Search->setAccessibleName(tr("Function filter"));
  FL->addWidget(Search);
  Functions = page(
      Session, {tr("Function"), tr("Address"), tr("Size"), tr("Instructions")},
      {"name", "address", "size", "instructions"}, "lineageFunctions",
      FunctionPane, {0});
  auto *Columns = Functions->table()->horizontalHeader();
  Columns->resizeSection(1, std::max(Columns->sectionSizeHint(1),
                                     Columns->fontMetrics().horizontalAdvance(
                                         QStringLiteral("0x0000000000000000")) +
                                         Columns->fontMetrics().height()));
  FL->addWidget(Functions, 1);
  Trace = button(tr("&Trace selected function"), "lineageTrace", FunctionPane);
  styleCommandButton(*Trace, toolIcon("xrefs"));
  FL->addWidget(Trace);
  Tabs->addTab(FunctionPane, icon("functions"), tr("Functions"));
  TracePane = new QWidget(Tabs);
  auto *TL = new QVBoxLayout(TracePane);
  TL->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
  TraceTitle = new ElidedLabel(TracePane);
  TraceTitle->setFullText(
      tr("Trace a function to see every reachable association "
         "and its shortest-path witness."));
  TL->addWidget(TraceTitle);
  auto *TraceTabs = new QTabWidget(TracePane);
  TraceTabs->setObjectName("lineageTraceTabs");
  if (embedded())
    TraceTabs->setUsesScrollButtons(true);
  TL->addWidget(TraceTabs, 1);
  TraceNodes = page(Session,
                    {tr("Function"), tr("Snapshot"), tr("Address"),
                     tr("Distance"), tr("Predecessor"), tr("Witness edge")},
                    {"name", "version_label", "address", "distance",
                     "predecessor", "witness_edge"},
                    "lineageTraceNodes", TraceTabs);
  TraceEdges =
      page(Session,
           {tr("Edge"), tr("State"), tr("Primary node"), tr("Secondary node"),
            tr("Source report"), tr("Method"), tr("Changes")},
           {"edge", "change_state", "primary", "secondary", "report", "step",
            "changes"},
           "lineageTraceEdges", TraceTabs);
  TraceConflicts =
      page(Session, {tr("Conflict"), tr("Kind"), tr("Snapshot"), tr("Members")},
           {"conflict", "kind", "version_label", "members"},
           "lineageTraceConflicts", TraceTabs);
  TraceTabs->addTab(TraceNodes, tr("Functions & witnesses"));
  TraceTabs->addTab(TraceEdges, tr("Direct evidence"));
  TraceTabs->addTab(TraceConflicts, tr("Conflicts"));
  auto *TraceHelp =
      label(tr("Distance counts report links. It is not a confidence score. "
               "Double-click a conflict to inspect its members."),
            TracePane);
  makeStatusLine(*TraceHelp);
  TL->addWidget(TraceHelp);
  Tabs->addTab(TracePane, icon("xrefs"), tr("Trace"));
  SourcesPane = new QWidget(Tabs);
  SourcesPane->setObjectName("lineageGraphPage");
  auto *SL = new QVBoxLayout(SourcesPane);
  SL->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
  SL->addWidget(label(tr("Diagram of the current source-report page; "
                         "layout does not indicate release order."),
                      SourcesPane));
  auto *GraphActions = new FlowLayout;
  auto *Fit = button(tr("Fit"), "lineageGraphFit", SourcesPane);
  auto *ZoomIn = button(tr("Zoom in"), "lineageGraphZoomIn", SourcesPane);
  auto *ZoomOut = button(tr("Zoom out"), "lineageGraphZoomOut", SourcesPane);
  styleCommandButton(*Fit, toolIcon("zoom_fit"));
  styleCommandButton(*ZoomIn, toolIcon("zoom_in"));
  styleCommandButton(*ZoomOut, toolIcon("zoom_out"));
  for (auto *B : {Fit, ZoomIn, ZoomOut})
    GraphActions->addWidget(B);
  SL->addLayout(GraphActions);
  auto *SourceSplit = new QSplitter(Qt::Vertical, SourcesPane);
  SourceSplit->setChildrenCollapsible(false);
  SL->addWidget(SourceSplit, 1);
  Graph = new LineageGraph(SourceSplit);
  Graph->setObjectName("lineageGraph");
  if (!embedded())
    Graph->setMinimumHeight(limits::kLineageGraphMinimumHeight);
  Sources =
      page(Session,
           {tr("Report"), tr("Primary snapshot"), tr("Secondary snapshot"),
            tr("State"), tr("Matches"), tr("Incomplete")},
           {"id", "primary_label", "secondary_label", "state", "matches",
            "incomplete"},
           "lineageSources", SourceSplit, {1, 2});
  SourceSplit->setStretchFactor(0, 1);
  SourceSplit->setStretchFactor(1, 1);
  SourceSplit->setSizes({limits::kLineageGraphInitialHeight,
                         limits::kLineageSourceInitialHeight});
  auto *SourceActions = new FlowLayout;
  Inspect = button(tr("Inspect source &evidence…"), "lineageInspectSource",
                   SourcesPane);
  Export =
      button(tr("Export original report…"), "lineageExportSource", SourcesPane);
  styleCommandButton(*Inspect, toolIcon("view_details"));
  styleCommandButton(*Export, toolIcon("file_produce"));
  SourceActions->addWidget(Inspect);
  SourceActions->addWidget(Export);
  SL->addLayout(SourceActions);
  Tabs->insertTab(embedded() ? 0 : Tabs->count(), SourcesPane, icon("graph"),
                  tr("Graph / sources"));
  InitialPage = FunctionPane;
  auto *ConflictPane = new QWidget(Tabs);
  auto *CL = new QVBoxLayout(ConflictPane);
  CL->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
  CL->addWidget(label(tr("Multiple functions from one snapshot, or an "
                         "explicitly rejected pair reached through other "
                         "reports, remain visible as conflicting evidence."),
                      ConflictPane));
  Conflicts = page(Session,
                   {tr("Conflict"), tr("Kind"), tr("Snapshot"),
                    tr("Source report"), tr("Members")},
                   {"conflict", "kind", "version_label", "report", "members"},
                   "lineageConflicts", ConflictPane);
  CL->addWidget(Conflicts, 1);
  Members = button(tr("Inspect conflict &members…"), "lineageConflictMembers",
                   ConflictPane);
  styleCommandButton(*Members, toolIcon("view_details"));
  CL->addWidget(Members);
  Tabs->addTab(ConflictPane, icon("message_warning"), tr("Conflicts"));
  auto *ReviewPane = new QWidget(Tabs);
  auto *RL = new QVBoxLayout(ReviewPane);
  RL->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
  RL->addWidget(label(tr("Latest manual assessments stay attached to their "
                         "original report and function pair. They do not "
                         "establish a patch verdict in other snapshots."),
                      ReviewPane));
  Reviews = page(Session,
                 {tr("Case"), tr("Assessment"), tr("Author"), tr("Pair active"),
                  tr("Source report")},
                 {"case", "assessment", "author", "active_pair", "report"},
                 "lineageReviews", ReviewPane);
  RL->addWidget(Reviews, 1);
  Details = new QPlainTextEdit(ReviewPane);
  Details->setReadOnly(true);
  Details->setProperty("readPanel", true);
  Details->setTabChangesFocus(true);
  Details->hide();
  Details->setAccessibleName(tr("Original assessment note and reference"));
  Details->setMaximumHeight(Details->fontMetrics().height() * 7);
  RL->addWidget(Details);
  Tabs->addTab(ReviewPane, icon("extensions_tasks"), tr("Assessments"));
  Releases = new LineageReleaseView(Session, Tabs);
  Tabs->addTab(Releases, icon("lineage"), tr("Releases"));
  connect(Releases, &LineageReleaseView::snapshotRequested, this,
          &LineageDialog::navigateToVersion);
  if (embedded()) {
    Pair = new PairView(*this);
    InitialPage = Pair;
    Tabs->insertTab(0, Pair, icon("compare"), tr("Compare snapshots"));
    Tabs->setTabVisible(0, false);
    Tabs->setCurrentWidget(SourcesPane);
    connect(Tabs, &QTabWidget::currentChanged, this, [this, Left] {
      const auto *Page = Tabs->currentWidget();
      Left->setVisible(Page != Pair &&
                       !Page->property("lineageDetail").toBool());
      if (Page == Pair)
        Pair->selectReport();
      Tabs->updateGeometry();
    });
  }
  Panes->setStretchFactor(0, 1);
  Panes->setStretchFactor(1, 3);
  Panes->setSizes(
      {limits::kLineageInitialWidth / 4, limits::kLineageInitialWidth * 3 / 4});
  auto *Bottom = new QHBoxLayout;
  Status = label(tr("Starting version graph worker…"), this);
  Status->setObjectName("lineageStatus");
  makeStatusLine(*Status);
  Progress = new QProgressBar(this);
  Progress->setRange(0, 0);
  Progress->setTextVisible(false);
  Bottom->addWidget(Status, 1);
  Bottom->addWidget(Progress);
  Root->addLayout(Bottom);
  // No button here is a default, but QDialog would press the default of a
  // list this window has opened for Return in its filter.  Adding
  // comparisons is what the window asks for first, in its own words.
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*Add);
  Filter.setSingleShot(true);
  Filter.setInterval(limits::kComparisonGraphDebounceMs);
  connect(Search, &QLineEdit::textChanged, &Filter,
          qOverload<>(&QTimer::start));
  connect(&Filter, &QTimer::timeout, this,
          [this] { selectVersion(CurrentVersion); });
  connect(&Session, &LineageSession::changed, this, [this] {
    if (!InitialLoad.isEmpty()) {
      auto Input = std::exchange(InitialLoad, {});
      if (Session.ready()) {
        load(std::move(Input));
        return;
      }
    }
    update();
    // If the first reports request stopped or failed, show its own
    // diagnostic and retry action rather than an empty comparison.
    if (Pair && !Session.busy() && Sources->rows().isEmpty() &&
        Tabs->isTabVisible(0)) {
      if (Tabs->currentWidget() == Pair)
        Tabs->setCurrentWidget(SourcesPane);
      Tabs->setTabVisible(0, false);
    }
    // A deliberate Stop is not permission to quit, even if the write
    // finished just before the worker received the cancellation request.
    if (Session.cancelRequested() && Closing != CloseState::StoppingReads) {
      Closing = CloseState::None;
      PendingOpenPath.clear();
    }
    // A page selection may change midway through handling a reply. Wait
    // for the session's notification, after any follow-up reads begin.
    if (Closing != CloseState::None && !Session.busy()) {
      Closing = CloseState::None;
      if (!Session.ready())
        return;
      if (embedded())
        QTimer::singleShot(0, this, &LineageDialog::workbenchCloseReady);
      else
        QTimer::singleShot(0, this, &QWidget::close);
    }
  });
  connect(&Session, &LineageSession::collectionChanged, this,
          &LineageDialog::loaded);
  connect(&Session, &LineageSession::requestInterrupted, this,
          [this](bool Cancelled) {
            if (!Cancelled || Closing != CloseState::StoppingReads)
              Closing = CloseState::None;
          });
  connect(&Session, &LineageSession::failed, this,
          [this] { PendingOpenPath.clear(); });
  connect(&Session, &LineageSession::saved, this,
          [this](const QString &Path, bool SourceReport) {
            if (SourceReport)
              return;
            Dirty = false;
            SavedPath = Path;
            if (!PendingOpenPath.isEmpty()) {
              const auto NextPath = std::exchange(PendingOpenPath, {});
              if (Closing == CloseState::None)
                QTimer::singleShot(0, this,
                                   [this, NextPath] { openGraph(NextPath); });
            }
          });
  connect(&Session, &LineageSession::progress, this,
          [this](const QJsonObject &P) {
            const auto Phase = P["phase"].toString();
            Status->setText(Session.cancelRequested() ? tr("Stopping…")
                            : Phase == "lineage:read" || Phase == "lineage:scan"
                                ? tr("Reading saved evidence…")
                            : Phase == "lineage:trace"
                                ? tr("Tracing function associations…")
                            : Phase == "lineage:save_publish"
                                ? tr("Saving evidence…")
                                : tr("Checking saved evidence…"));
          });
  connect(Add, &QPushButton::clicked, this, [this] {
    addComparisons(QFileDialog::getOpenFileNames(
        this, tr("Add saved comparisons"), {},
        tr("NeverD comparisons (*.nddiff);;All files (*)")));
  });
  connect(Open, &QPushButton::clicked, this, [this] {
    openGraph(QFileDialog::getOpenFileName(
        this, tr("Open version comparison graph"), {},
        tr("NeverD version graphs (*.ndlineage);;All files (*)")));
  });
  connect(Save, &QPushButton::clicked, this, [this] { save(this); });
  connect(Cancel, &QPushButton::clicked, &Session, &LineageSession::cancel);
  connect(OptionsButton, &QPushButton::clicked, this, &LineageDialog::options);
  connect(Rename, &QPushButton::clicked, this, &LineageDialog::metadata);
  connect(Versions, &LineagePageView::selectionChanged, this,
          [this](const QJsonObject &R) {
            if (!R.isEmpty())
              selectVersion(R["id"].toString());
            update();
          });
  connect(Versions, &LineagePageView::pageChanged, this,
          [this](const QJsonArray &Rows) {
            Labels.clear();
            for (const auto &R : Rows) {
              const auto V = R.toObject();
              Labels[V["id"].toString()] = V["label"].toString();
            }
            Graph->setLabels(Labels);
            updateTitles();
          });
  connect(Functions, &LineagePageView::selectionChanged, this,
          [this] { update(); });
  connect(Trace, &QPushButton::clicked, this,
          [this] { trace(Functions->selected()); });
  connect(Functions, &LineagePageView::activated, this, &LineageDialog::trace);
  connect(Sources, &LineagePageView::selectionChanged, this,
          [this](const QJsonObject &Row) {
            Graph->setCurrentReport(Row["id"].toString());
            update();
          });
  connect(Sources, &LineagePageView::pageChanged, this,
          [this](const QJsonArray &Rows) {
            Graph->setReports(Rows);
            updateTitles();
          });
  connect(Sources, &LineagePageView::activated, this,
          [this](const QJsonObject &R) { activateReport(R["id"].toString()); });
  connect(Inspect, &QPushButton::clicked, this,
          [this] { source(Sources->selected()["id"].toString()); });
  connect(Export, &QPushButton::clicked, this, [this] {
    const auto ID = Sources->selected()["id"].toString();
    const auto Path =
        QFileDialog::getSaveFileName(this, tr("Export original comparison"), {},
                                     tr("NeverD comparison (*.nddiff)"));
    if (!ID.isEmpty() && !Path.isEmpty())
      Session.save(Path, ID);
  });
  connect(Conflicts, &LineagePageView::selectionChanged, this,
          [this] { update(); });
  connect(Conflicts, &LineagePageView::activated, this,
          &LineageDialog::members);
  connect(TraceConflicts, &LineagePageView::activated, this,
          &LineageDialog::members);
  connect(Members, &QPushButton::clicked, this,
          [this] { members(Conflicts->selected()); });
  connect(TraceEdges, &LineagePageView::activated, this,
          [this](const QJsonObject &R) { source(R["report"].toString()); });
  connect(Reviews, &LineagePageView::selectionChanged, this,
          [this](const QJsonObject &R) {
            Details->setVisible(!R.isEmpty());
            if (R.isEmpty()) {
              Details->clear();
              return;
            }
            Details->setPlainText(
                tr("Note: %1\nReference: %2\nPrimary: %3  Secondary: "
                   "%4\nSupersedes: %5")
                    .arg(R["note"].toString(), R["reference"].toString(),
                         R["primary"].toString(), R["secondary"].toString(),
                         R["supersedes"].toString()));
          });
  connect(Graph, &LineageGraph::versionActivated, this,
          &LineageDialog::navigateToVersion);
  connect(Graph, &LineageGraph::reportActivated, this,
          &LineageDialog::activateReport);
  connect(Fit, &QPushButton::clicked, Graph, &LineageGraph::fit);
  connect(ZoomIn, &QPushButton::clicked, Graph, [this] { Graph->zoom(true); });
  connect(ZoomOut, &QPushButton::clicked, Graph,
          [this] { Graph->zoom(false); });
  update();
}

void LineageDialog::addComparisons(const QStringList &Paths) {
  if (!Paths.isEmpty())
    load({{"reports", QJsonArray::fromStringList(Paths)},
          {"append", !Session.revision().isEmpty()}});
}

void LineageDialog::openGraph(const QString &Path) {
  if (!Path.isEmpty())
    load({{"path", Path}});
}

void LineageDialog::load(QJsonObject Input) {
  if (Session.busy() || !InitialLoad.isEmpty()) {
    Status->setText(
        LineageSession::tr("Version graph worker is unavailable or stopping."));
    return;
  }
  // File drops can create the page and deliver its input before the worker
  // announces its capabilities. Retain that first input, not a queue.
  if (!Session.ready()) {
    if (Session.message().isEmpty())
      InitialLoad = std::move(Input);
    return;
  }
  const auto Path = Input.value("path").toString();
  if (!Path.isEmpty() && Dirty) {
    const auto Choice = QMessageBox::question(
        this, tr("Save current graph?"),
        tr("Save the current graph and snapshot labels before opening "
           "another graph?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (Choice == QMessageBox::Cancel)
      return;
    // The question runs a nested event loop. A debounced filter may
    // have started a page read while the user was choosing.
    if (!Session.ready() || Session.busy()) {
      Status->setText(LineageSession::tr(
          "Version graph worker is unavailable or stopping."));
      return;
    }
    if (Choice == QMessageBox::Save) {
      if (save(this))
        PendingOpenPath = Path;
      return;
    }
  }
  Input["options"] = Options;
  Session.load(Input);
}

void LineageDialog::update() {
  const bool Ready = Session.ready() && !Session.busy();
  Add->setEnabled(Ready);
  Open->setEnabled(Ready);
  OptionsButton->setEnabled(Ready);
  Save->setEnabled(Ready && !Session.revision().isEmpty());
  Rename->setEnabled(Ready && !Versions->selected().isEmpty());
  Trace->setEnabled(Ready && !Functions->selected().isEmpty());
  Inspect->setEnabled(Ready && !Sources->selected().isEmpty());
  Export->setEnabled(Inspect->isEnabled());
  if (Pair)
    Pair->controls();
  Members->setEnabled(Ready && !Conflicts->selected().isEmpty());
  Cancel->setEnabled(Session.cancellable() && !Session.cancelRequested());
  Progress->setVisible(Session.busy());
  if (!Session.busy()) {
    Status->setText(!Session.message().isEmpty() ? Session.message()
                    : Session.ready() ? tr("Ready")
                                      : tr("Starting version graph worker…"));
  }
  if (!Session.summary().isEmpty()) {
    const auto &S = Session.summary();
    Summary->setText(tr("Snapshots: %1 · Source reports: %2 · Functions: %3 · "
                        "Conflict groups: %4 · Incomplete reports: %5%6")
                         .arg(S["versions"].toInteger())
                         .arg(S["reports"].toInteger())
                         .arg(S["nodes"].toInteger())
                         .arg(S["conflicts"].toInteger())
                         .arg(S["incomplete_reports"].toInteger())
                         .arg(Dirty ? tr(" · unsaved") : QString()));
  }
}
void LineageDialog::loaded(bool Appended, const QString &OpenedPath) {
  const auto SelectedReport =
      Appended ? Sources->selected().value("id").toString() : QString();
  const auto SourceOffset =
      Appended && Sources->offset() < Session.summary()["reports"].toInteger()
          ? Sources->offset()
          : 0;
  Sources->clear();
  if (Pair) {
    Pair->reset();
    Tabs->setTabVisible(0, true);
    for (int Index = Tabs->count() - 1; Index >= 0; --Index) {
      auto *Page = Tabs->widget(Index);
      if (Page->property("lineageDetail").toBool()) {
        if (Page == Tabs->currentWidget())
          Tabs->setCurrentWidget(Pair);
        Tabs->removeTab(Index);
        delete Page;
      }
    }
  }
  auto *SelectedTab = Appended ? Tabs->currentWidget() : InitialPage;
  const auto SelectedVersion =
      Appended ? Versions->selected().value("id").toString() : QString();
  const auto VersionOffset =
      Appended && Versions->offset() < Session.summary()["versions"].toInteger()
          ? Versions->offset()
          : 0;
  Filter.stop();
  if (!Appended) {
    SavedPath = OpenedPath;
    const QSignalBlocker BlockSearch(Search);
    Search->clear();
  }
  if (!Appended || Session.summary()["versions"].toInteger() == 0) {
    CurrentVersion.clear();
    Graph->setCurrentVersion({});
    TraceVersion.clear();
    TraceAddress.clear();
    FunctionTitle->setFullText(
        tr("Select a snapshot to browse all retained functions."));
    TraceTitle->setFullText(
        tr("Trace a function to see every reachable association "
           "and its shortest-path witness."));
  }
  // Only the successful response for an opened graph can mark it saved.
  Dirty = Appended || OpenedPath.isEmpty();
  Labels.clear();
  for (auto *P : {Versions, Functions, Conflicts, Reviews, TraceNodes,
                  TraceEdges, TraceConflicts})
    P->clear();
  Graph->setCurrentReport({});
  Graph->setReports({});
  Details->clear();
  Details->hide();
  Versions->setQuery({{"kind", "versions"}}, SelectedVersion, VersionOffset);
  Sources->setQuery({{"kind", "reports"}}, SelectedReport, SourceOffset);
  Conflicts->setQuery({{"kind", "conflicts"}});
  Reviews->setQuery({{"kind", "reviews"}});
  Releases->setOptions(Options);
  Releases->reload(Appended);
  if (!TraceVersion.isEmpty())
    trace({{"version", TraceVersion}, {"address", TraceAddress}});
  Tabs->setCurrentWidget(SelectedTab);
  update();
}
QString LineageDialog::versionLabel(const QString &ID) const {
  if (Labels.contains(ID))
    return Labels[ID];
  for (const auto &Value : Sources->rows()) {
    const auto Row = Value.toObject();
    for (const auto &Side :
         {QStringLiteral("primary"), QStringLiteral("secondary")})
      if (Row[Side + "_version"].toString() == ID)
        return Row[Side + "_label"].toString(ID);
  }
  return ID;
}
void LineageDialog::updateTitles() {
  Releases->setSnapshot(CurrentVersion, versionLabel(CurrentVersion));
  if (!CurrentVersion.isEmpty())
    FunctionTitle->setFullText(
        tr("Functions in %1").arg(versionLabel(CurrentVersion)));
  if (!TraceVersion.isEmpty())
    TraceTitle->setFullText(tr("Trace from %1 in %2")
                                .arg(TraceAddress, versionLabel(TraceVersion)));
}
void LineageDialog::navigateToVersion(const QString &ID) {
  bool Selected = false;
  const auto &Rows = Versions->rows();
  for (int I = 0; I < Rows.size(); ++I)
    if (Rows[I].toObject()["id"].toString() == ID) {
      if (Versions->selected()["id"].toString() == ID)
        selectVersion(ID);
      else
        Versions->table()->setCurrentIndex(
            Versions->table()->model()->index(I, 0));
      Selected = true;
      break;
    }
  if (!Selected) {
    Versions->table()->setCurrentIndex({});
    selectVersion(ID);
  }
  Tabs->setCurrentWidget(FunctionPane);
}
void LineageDialog::selectVersion(const QString &ID) {
  if (ID.isEmpty())
    return;
  CurrentVersion = ID;
  Graph->setCurrentVersion(ID);
  updateTitles();
  Functions->setQuery(
      {{"kind", "functions"}, {"version", ID}, {"search", Search->text()}});
}
void LineageDialog::trace(const QJsonObject &Row) {
  if (Row["version"].toString().isEmpty() ||
      Row["address"].toString().isEmpty())
    return;
  TraceVersion = Row["version"].toString();
  TraceAddress = Row["address"].toString();
  updateTitles();
  for (const auto &[View, Kind] : {std::pair{TraceNodes, "trace_nodes"},
                                   {TraceEdges, "trace_edges"},
                                   {TraceConflicts, "trace_conflicts"}})
    View->setQuery(
        {{"kind", Kind}, {"version", TraceVersion}, {"address", TraceAddress}});
  Tabs->setCurrentWidget(TracePane);
}
void LineageDialog::activateReport(const QString &Report) {
  if (!Pair) {
    source(Report);
    return;
  }
  for (int Row = 0; Row < Sources->rows().size(); ++Row) {
    if (Sources->rows().at(Row).toObject()["id"] != Report)
      continue;
    auto *Table = Sources->table();
    Table->setCurrentIndex(Table->model()->index(Row, 0));
    Tabs->setCurrentWidget(Pair);
    Pair->setFocus(Qt::TabFocusReason);
    break;
  }
}

QWidget *LineageDialog::detail(QWidget *Parent, const char *Name,
                               const QString &Title) {
  QWidget *Page;
  if (Pair) {
    Page = new QWidget(Tabs);
    Page->setProperty("lineageDetail", true);
    Page->setProperty("lineageReport", Parent->property("lineageReport"));
  } else {
    auto *Window = new QDialog(Parent);
    connect(&Session, &LineageSession::collectionChanged, Window,
            &QDialog::close);
    Window->resize(limits::kComparisonCounterpartInitialWidth,
                   limits::kComparisonCounterpartInitialHeight);
    Page = Window;
  }
  Page->setWindowTitle(Title);
  Page->setObjectName(Name);
  return Page;
}

void LineageDialog::showDetail(QWidget *Page, QWidget *Owner) {
  if (!Pair) {
    showModelessDialog(static_cast<QDialog *>(Page), Owner);
    return;
  }
  // Keep one live page per kind. Retiring it also detaches the worker
  // callbacks owned by its old tables.
  for (int I = Tabs->count() - 1; I >= 0; --I) {
    auto *Old = Tabs->widget(I);
    if (Old->objectName() == Page->objectName()) {
      Tabs->removeTab(I);
      delete Old;
    }
  }
  Page->layout()->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
  const QPointer<QWidget> Back = Tabs->currentWidget();
  // A nested detail can remain open when the graph selection changes.
  // Keep the original report visible, independent of the current picker.
  const auto Report = Page->property("lineageReport").toString();
  auto Title = Page->windowTitle();
  if (!Report.isEmpty())
    Title += " · " + Report.left(limits::kLineageDigestDisplayCharacters);
  const auto Index = Tabs->addTab(Page, icon("view_details"), Title);
  if (!Report.isEmpty())
    Tabs->setTabToolTip(Index, tr("Source report") + ": " + Report);
  auto *Close = makeRowTool(Tabs->tabBar(), icon("close_small"));
  Close->setObjectName("lineageDetailClose");
  Close->setToolTip(tr("Close"));
  Close->setAccessibleName(Close->toolTip());
  Tabs->tabBar()->setTabButton(Index, QTabBar::RightSide, Close);
  connect(Close, &QToolButton::clicked, Page, [this, Page, Back] {
    if (Tabs->currentWidget() == Page) {
      if (Back && Tabs->indexOf(Back) >= 0)
        Tabs->setCurrentWidget(Back);
      else
        Tabs->setCurrentWidget(Pair);
      if (Tabs->currentWidget() == Pair)
        Pair->setFocus(Qt::OtherFocusReason);
    }
    Tabs->removeTab(Tabs->indexOf(Page));
    Page->deleteLater();
  });
  Tabs->setCurrentWidget(Page);
}

void LineageDialog::members(const QJsonObject &Conflict) {
  if (!Conflict.contains("conflict"))
    return;
  auto *D = detail(this, "lineageConflictDetail",
                   tr("Conflicting function associations"));
  auto *L = new QVBoxLayout(D);
  L->addWidget(label(
      tr("These members remain in conflict. No counterpart or patch assessment "
         "is selected automatically. Activate a member to trace its evidence."),
      D));
  auto *P =
      page(Session, {tr("Function"), tr("Snapshot"), tr("Address"), tr("Node")},
           {"name", "version_label", "address", "node"},
           "lineageConflictDetailPage", D);
  L->addWidget(P);
  P->setQuery({{"kind", "conflict_members"}, {"index", Conflict["conflict"]}});
  connect(P, &LineagePageView::activated, this, &LineageDialog::trace);
  showDetail(D, this);
}
void LineageDialog::source(const QString &Report) {
  if (Report.isEmpty())
    return;
  auto *D =
      detail(this, "lineageSourceEvidence", tr("Original comparison evidence"));
  auto *L = new QVBoxLayout(D);
  const auto Description =
      tr("Source report: %1\nAmbiguities and manual decisions "
         "remain report-local. Region hypotheses retain their "
         "original coordinates; full records remain in the exported report.");
  auto *Header = label(Description.arg(Report), D);
  if (Pair) {
    D->setProperty("lineageReport", Report);
    Header->setToolTip(Report);
    Header->setAccessibleName(Header->text());
    Header->setText(
        Description.arg(shortDigest(Report, Header->fontMetrics())));
  }
  L->addWidget(Header);
  auto *T = new QTabWidget(D);
  L->addWidget(T);
  const auto AddPage = [&](const QString &Title, const char *Kind,
                           const QStringList &Titles, const QStringList &Keys) {
    auto *P = page(Session, Titles, Keys, Kind, T);
    T->addTab(P, Title);
    P->setQuery({{"kind", Kind}, {"report", Report}, {"latest", false}});
    return P;
  };
  auto *ReviewsPage = AddPage(
      tr("Assessment history"), "reviews",
      {tr("Case"), tr("Assessment"), tr("Author"), tr("Latest"), tr("Note")},
      {"case", "assessment", "author", "latest", "note"});
  (void)ReviewsPage;
  const auto AddOther = [&](const QString &Title, const char *Kind,
                            const QStringList &Titles,
                            const QStringList &Keys) {
    auto *P = page(Session, Titles, Keys, Kind, T);
    T->addTab(P, Title);
    P->setQuery({{"kind", Kind}, {"report", Report}});
    return P;
  };
  auto *Ambiguities =
      AddOther(tr("Ambiguous candidates"), "ambiguities",
               {tr("Group"), tr("Method"), tr("Primary candidates"),
                tr("Secondary candidates")},
               {"index", "step", "primary_count", "secondary_count"});
  AddOther(tr("Decision history"), "decisions",
           {tr("Event"), tr("Decision"), tr("Primary"), tr("Secondary")},
           {"index", "kind", "primary", "secondary"});
  AddOther(tr("Warnings"), "warnings", {tr("Report and history warnings")},
           {"warning"});
  for (const auto &[Title, Kind, AnchorKind] :
       {std::tuple{tr("Native regions"), "native_regions",
                   "native_region_anchors"},
        std::tuple{tr("SSA regions"), "flow_regions", "flow_region_anchors"}}) {
    auto *Regions = AddOther(
        Title, Kind,
        {tr("Hypothesis"), tr("Explanation"), tr("Anchors"), tr("Ambiguous")},
        {"id", "explanations", "anchor_count", "ambiguous"});
    connect(
        Regions, &LineagePageView::activated, D,
        [this, D, Report, AnchorKind](const QJsonObject &Row) {
          if (!Row.contains("index"))
            return;
          auto *Detail =
              detail(D, "lineageRegionAnchors", tr("Original region anchors"));
          auto *Layout = new QVBoxLayout(Detail);
          Layout->addWidget(label(
              tr("Saved region evidence is not an accepted function "
                 "association. Copy a row to inspect all retained fields; "
                 "export the source for complete SSA node mappings."),
              Detail));
          if (Row["call_evidence"] == "current_function_correspondence") {
            auto *Notice = label(
                tr("Calls in these saved spans rely on the source report's "
                   "function pairs. They do not prove equivalent callee "
                   "behavior."),
                Detail);
            Notice->setObjectName("lineageRegionCallEvidence");
            Layout->addWidget(Notice);
          }
          const bool Native = QByteArray(AnchorKind) == "native_region_anchors";
          auto *P = page(
              Session,
              Native ? QStringList{tr("Anchor"), tr("Primary function index"),
                                   tr("Secondary function index"),
                                   tr("Primary instructions"),
                                   tr("Secondary instructions")}
                     : QStringList{tr("Anchor"), tr("Primary function"),
                                   tr("Secondary function"), tr("SSA nodes"),
                                   tr("Open control frontier")},
              Native ? QStringList{"index", "primary_function_index",
                                   "secondary_function_index",
                                   "primary_instruction_count",
                                   "secondary_instruction_count"}
                     : QStringList{"index", "primary_function",
                                   "secondary_function", "node_count",
                                   "open_control_frontier"},
              AnchorKind, Detail);
          Layout->addWidget(P);
          P->setQuery({{"kind", AnchorKind},
                       {"report", Report},
                       {"index", Row["index"]}});
          showDetail(Detail, D);
        });
    const bool Native = QByteArray(AnchorKind) == "native_region_anchors";
    if (!Session.summary()["supports_all_region_anchors"].toBool())
      continue;
    const auto *AllKind = Native ? "native_anchors" : "flow_anchors";
    auto *AllPane = new QWidget(T);
    auto *AllLayout = new QVBoxLayout(AllPane);
    AllLayout->addWidget(
        label(tr("Saved region evidence is not an accepted function "
                 "association. Copy a row to inspect all retained fields; "
                 "export the source for complete SSA node mappings."),
              AllPane));
    auto *CallNotice = label(
        tr("Calls in these saved spans rely on the source report's "
           "function pairs. They do not prove equivalent callee behavior."),
        AllPane);
    CallNotice->setObjectName("lineageRegionCallEvidence");
    CallNotice->hide();
    AllLayout->addWidget(CallNotice);
    auto *All = page(
        Session,
        Native ? QStringList{tr("Anchor"), tr("Primary function index"),
                             tr("Secondary function index"),
                             tr("Primary instructions"),
                             tr("Secondary instructions")}
               : QStringList{tr("Anchor"), tr("Primary function"),
                             tr("Secondary function"), tr("SSA nodes"),
                             tr("Open control frontier")},
        Native ? QStringList{"index", "primary_function_index",
                             "secondary_function_index",
                             "primary_instruction_count",
                             "secondary_instruction_count"}
               : QStringList{"index", "primary_function", "secondary_function",
                             "node_count", "open_control_frontier"},
        AllKind, AllPane);
    AllLayout->addWidget(All);
    T->addTab(AllPane, Native ? tr("All native spans") : tr("All SSA spans"));
    connect(All, &LineagePageView::pageChanged, CallNotice,
            [CallNotice](const QJsonArray &Rows) {
              CallNotice->setVisible(!Rows.isEmpty() &&
                                     Rows.first().toObject()["call_evidence"] ==
                                         "current_function_correspondence");
            });
    All->setQuery({{"kind", AllKind}, {"report", Report}});
  }
  connect(
      Ambiguities, &LineagePageView::activated, D,
      [this, D, Report](const QJsonObject &Row) {
        if (!Row.contains("index"))
          return;
        auto *Members =
            detail(D, "lineageAmbiguityMembers", tr("Unresolved candidates"));
        auto *Layout = new QVBoxLayout(Members);
        Layout->addWidget(label(tr("Candidates are not accepted associations. "
                                   "Both sides retain every listed candidate."),
                                Members));
        auto *Sides = new QTabWidget(Members);
        Layout->addWidget(Sides);
        for (const auto &[Title, Kind] :
             {std::pair{tr("Primary"), "ambiguity_primary"},
              {tr("Secondary"), "ambiguity_secondary"}}) {
          auto *P =
              page(Session, {tr("Function"), tr("Address"), tr("Snapshot")},
                   {"name", "address", "version_label"}, Kind, Sides);
          Sides->addTab(P, Title);
          P->setQuery(
              {{"kind", Kind}, {"report", Report}, {"index", Row["index"]}});
        }
        showDetail(Members, D);
      });
  showDetail(D, this);
}
void LineageDialog::metadata() {
  const auto Row = Versions->selected();
  if (Row.isEmpty())
    return;
  QDialog D(this);
  D.setWindowTitle(tr("Snapshot label and branch"));
  D.setWindowIcon(icon("rename"));
  D.setMinimumWidth(::neverd::limits::gui_config::kMainWindowInputDialogWidth);
  auto *L = new QFormLayout(&D);
  auto *Name = new QLineEdit(Row["label"].toString(), &D);
  auto *Branch = new QLineEdit(Row["branch"].toString(), &D);
  Name->setMaxLength(std::numeric_limits<int>::max());
  Branch->setMaxLength(std::numeric_limits<int>::max());
  L->addRow(tr("&Label"), Name);
  L->addRow(tr("&Branch"), Branch);
  L->addRow(label(tr("These labels describe your analysis. They do not assert "
                     "release ancestry."),
                  &D));
  auto *Buttons = new QDialogButtonBox(
      QDialogButtonBox::Save | QDialogButtonBox::Cancel, &D);
  L->addRow(Buttons);
  connect(Buttons, &QDialogButtonBox::accepted, &D, &QDialog::accept);
  connect(Buttons, &QDialogButtonBox::rejected, &D, &QDialog::reject);
  connect(
      Name, &QLineEdit::textChanged, Buttons, [Buttons](const QString &Text) {
        Buttons->button(QDialogButtonBox::Save)->setEnabled(!Text.isEmpty());
      });
  if (D.exec() != QDialog::Accepted)
    return;
  load({{"append", true},
        {"version_updates",
         QJsonArray{QJsonObject{{"id", Row["id"]},
                                {"label", Name->text()},
                                {"branch", Branch->text()}}}}});
}
void LineageDialog::options() {
  WrappingDialog D(this);
  D.setWindowTitle(tr("Version graph resource settings"));
  D.setWindowIcon(icon("options"));
  D.setMinimumWidth(::neverd::limits::gui_config::kMainWindowInputDialogWidth);
  auto *Root = new QVBoxLayout(&D);
  auto *L = new QFormLayout;
  Root->addLayout(L);
  L->setRowWrapPolicy(QFormLayout::WrapLongRows);
  QMap<QString, QLineEdit *> Inputs;
  const auto AddField = [&](const QString &Key, const QString &Title,
                            qint64 Default) {
    auto *E = new QLineEdit(
        QString::number(Options.value(Key).toInteger(Default)), &D);
    E->setValidator(
        new QRegularExpressionValidator(QRegularExpression("[0-9]{1,19}"), E));
    E->setObjectName("lineageOption_" + Key);
    // Keep a full work allowance and the text insets in view. A size hint
    // alone still lets a long label squeeze the last digits off screen.
    E->setMinimumWidth(E->fontMetrics().horizontalAdvance(
        QStringLiteral("  %1  ").arg(std::numeric_limits<qint64>::max())));
    Inputs[Key] = E;
    L->addRow(Title, E);
  };
  AddField("max_source_bytes", tr("Report text and labels (bytes)"),
           ::neverd::limits::diff::kDefaultLineageSourceBytes);
  AddField("max_nodes", tr("Function and release records"),
           ::neverd::limits::diff::kDefaultLineageNodes);
  AddField("max_edges", tr("Association and parent link records"),
           ::neverd::limits::diff::kDefaultLineageEdges);
  AddField("max_work", tr("Processing work allowance"),
           ::neverd::limits::diff::kDefaultLineageWork);
  AddField("timeout_ms", tr("Deadline (milliseconds, 0: none)"), 0);
  auto *Hint = label(
      tr("Replacement accounts for the current collection, its trace and the "
         "candidate. A limit stops the operation and preserves the current "
         "graph. Report text allowance is not a process-memory limit."),
      &D);
  Hint->setProperty("statusLine", true);
  Root->addWidget(Hint);
  auto *Notice = new QHBoxLayout;
  auto *Mark = new IconLabel(icon("message_critical"), &D);
  Mark->hide();
  auto *Error = label({}, &D);
  Error->setObjectName("lineageOptionsError");
  Notice->addWidget(Mark, 0, Qt::AlignTop);
  Notice->addWidget(Error, 1);
  Root->addLayout(Notice);
  Root->addStretch();
  auto *Buttons = new QDialogButtonBox(
      QDialogButtonBox::Save | QDialogButtonBox::Cancel, &D);
  Root->addWidget(Buttons);

  // A text selection only identifies the rejected field until focus moves.
  QLineEdit *Invalid = nullptr;
  const auto Report = [&](QLineEdit *Field, QString Text) {
    if (Invalid && Invalid != Field) {
      setStatusTone(*static_cast<QLabel *>(L->labelForField(Invalid)), {});
      Invalid->setAccessibleDescription({});
    }
    Invalid = Field;
    if (Field) {
      auto *Caption = static_cast<QLabel *>(L->labelForField(Field));
      setStatusTone(*Caption, QStringLiteral("error"));
      Text.prepend(Caption->text() + QStringLiteral(" — "));
      Field->setAccessibleDescription(Text);
    }
    Mark->setVisible(Field != nullptr);
    setStatusMessage(*Error, *Mark, Text);
  };
  for (auto *E : std::as_const(Inputs))
    connect(E, &QLineEdit::textChanged, &D, [&, E] {
      if (Invalid == E)
        Report(nullptr, {});
    });
  QJsonObject Next;
  connect(Buttons, &QDialogButtonBox::accepted, &D, [&] {
    Next = {};
    for (auto It = Inputs.begin(); It != Inputs.end(); ++It) {
      bool OK = false;
      const auto N = It.value()->text().toLongLong(&OK);
      const auto Maximum =
          It.key() == "max_source_bytes"
              ? qint64(::neverd::limits::diff::kMaxSavedComparisonBytes)
          : It.key() == "timeout_ms"
              ? qint64(::neverd::limits::diff::kMaxTimeoutMilliseconds)
          : It.key() == "max_nodes" || It.key() == "max_edges"
              ? qint64(std::numeric_limits<uint32_t>::max() - 1)
              : std::numeric_limits<qint64>::max();
      if (!OK || N < 0 || N > Maximum || (It.key() != "timeout_ms" && N == 0)) {
        Report(It.value(),
               tr("Enter a value from %1 to %2 for the highlighted field.")
                   .arg(It.key() == "timeout_ms" ? 0 : 1)
                   .arg(Maximum));
        It.value()->setFocus();
        It.value()->selectAll();
        return;
      }
      Next[It.key()] = N;
    }
    D.accept();
  });
  connect(Buttons, &QDialogButtonBox::rejected, &D, &QDialog::reject);
  if (D.exec() != QDialog::Accepted)
    return;
  Options = Next;
  Session.setQueryOptions(Options);
  Releases->setOptions(Options);
  Status->setText(
      tr("Resource settings will apply to subsequent loads and queries."));
}
bool LineageDialog::save(QWidget *Owner) {
  const auto Path = QFileDialog::getSaveFileName(
      Owner, tr("Save version comparison graph"), SavedPath,
      tr("NeverD version graphs (*.ndlineage)"));
  if (Path.isEmpty() || !Session.ready() || Session.busy())
    return false;
  Session.save(Path);
  return true;
}

bool LineageDialog::handleShortcut(QKeyEvent *Event) {
  const auto *Focus = QApplication::focusWidget();
  if (!Focus || Focus->window() != window() ||
      (Focus != this && !isAncestorOf(Focus)) ||
      QApplication::activePopupWidget() || QApplication::activeModalWidget())
    return false;

  // Claim the override before the workbench's window shortcuts are matched.
  // A second QAction with the same key would make both actions ambiguous.
  const bool Press = Event->type() == QEvent::KeyPress;
  if (Event->matches(QKeySequence::Find)) {
    if (Press) {
      auto *Field = Releases->findChild<QLineEdit *>("lineageReleaseSearch");
      if (!Field || !Field->isVisible() || !Field->isEnabled()) {
        Tabs->setCurrentWidget(FunctionPane);
        Field = Search;
      }
      Field->setFocus(Qt::ShortcutFocusReason);
      Field->selectAll();
    }
  } else if (Event->matches(QKeySequence::Save)) {
    if (Press && !Event->isAutoRepeat())
      Save->click();
  } else {
    if (!Graph->isVisible())
      return false;
    const auto Key = Event->key();
    auto Modifiers = Event->modifiers() & ~Qt::KeypadModifier;
    if (Key == Qt::Key_Plus)
      Modifiers &= ~Qt::ShiftModifier;
    const bool Ctrl = Modifiers == Qt::ControlModifier;
    const bool Plain = Graph->hasFocus() && Modifiers == Qt::NoModifier;
    const bool Fit = (Ctrl && Key == Qt::Key_0) || (Plain && Key == Qt::Key_W);
    const bool In =
        Event->matches(QKeySequence::ZoomIn) ||
        ((Ctrl || Plain) && (Key == Qt::Key_Equal || Key == Qt::Key_Plus));
    const bool Out = Event->matches(QKeySequence::ZoomOut) ||
                     ((Ctrl || Plain) && Key == Qt::Key_Minus);
    if (!Fit && !In && !Out)
      return false;
    if (Press) {
      if (Fit)
        Graph->fit();
      else
        Graph->zoom(In);
    }
  }
  Event->accept();
  return true;
}

bool LineageDialog::event(QEvent *Event) {
  if (embedded() &&
      (Event->type() == QEvent::ShortcutOverride ||
       Event->type() == QEvent::KeyPress) &&
      handleShortcut(static_cast<QKeyEvent *>(Event)))
    return true;
  // Only layout and resize require post-processing. In particular a deferred
  // delete can finish the dialog inside the base event handler.
  if (Event->type() != QEvent::LayoutRequest && Event->type() != QEvent::Resize)
    return WorkbenchTool::event(Event);
  const auto Result = WorkbenchTool::event(Event);
  if (layout()) {
    if (embedded() && Panes && Panes->count() == 2 &&
        !Panes->widget(0)->isHidden()) {
      // Stack the same two panes rather than rebuilding the views. Keep the
      // native side-by-side baseline, or more for wide translated controls.
      const auto Combined = Panes->widget(0)->minimumSizeHint().width() +
                            Panes->widget(1)->minimumSizeHint().width() +
                            Panes->handleWidth();
      const auto Direction =
          Panes->contentsRect().width() <=
                  std::max(limits::kLineageMinimumWidth, Combined)
              ? Qt::Vertical
              : Qt::Horizontal;
      if (Direction != Panes->orientation())
        Panes->setOrientation(Direction);
    }
    // Include the custom frame's content margins, as well as the layout's
    // own margins. Explicit baseline minima otherwise prevent Qt from growing
    // either axis when translated controls or theme fonts need more room.
    auto Minimum = layout()->totalMinimumSize();
    if (!embedded())
      Minimum = Minimum.expandedTo(
          QSize(limits::kLineageMinimumWidth, limits::kLineageMinimumHeight));
    Minimum.setHeight(
        std::max(Minimum.height(), layout()->totalMinimumHeightForWidth(
                                       std::max(width(), Minimum.width()))));
    setMinimumSize(Minimum);
  }
  return Result;
}

bool LineageDialog::requestWorkbenchClose(QWidget *Owner) {
  if (Closing != CloseState::None || Session.cancelRequested())
    return false;
  if (Session.busy()) {
    // A save, export or edit must reach its own terminal response. The
    // retried close will consult the resulting graph, not the old one.
    if (Session.onlyReadsPending()) {
      Closing = CloseState::StoppingReads;
      Session.cancel();
    } else {
      Closing = CloseState::Waiting;
    }
    return false;
  }
  if (Dirty) {
    const auto Choice = QMessageBox::question(
        Owner, tr("Save version graph?"),
        tr("Save the current graph and snapshot labels before closing?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (Choice == QMessageBox::Cancel)
      return false;
    if (Choice == QMessageBox::Save) {
      if (save(Owner))
        Closing = CloseState::Waiting;
      return false;
    }
  }
  return true;
}

void LineageDialog::closeEvent(QCloseEvent *Event) {
  if (!embedded()) {
    if (!requestWorkbenchClose(this)) {
      Event->ignore();
      return;
    }
    QSettings().setValue("lineage/geometry", saveGeometry());
  }
  WorkbenchTool::closeEvent(Event);
}
} // namespace neverd::gui
