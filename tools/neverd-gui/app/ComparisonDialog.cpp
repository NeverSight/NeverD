//===- ComparisonDialog.cpp - Binary comparison review window ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Native resizable review UI. Views share the published revision and preserve
/// explicit partial, unavailable and stale states alongside their evidence.
//===----------------------------------------------------------------------===//

#include "ComparisonDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "BidiText.h"
#include "ComparisonChangesDialog.h"
#include "ComparisonCounterpartDialog.h"
#include "ComparisonFlowDialog.h"
#include "ComparisonGraph.h"
#include "ComparisonImpactDialog.h"
#include "ComparisonModel.h"
#include "ComparisonRegionsDialog.h"
#include "ComparisonReviewDialog.h"
#include "ComparisonSourceView.h"
#include "ComparisonValidationDialog.h"
#include "CopyFeedback.h"
#include "DevicePixels.h"
#include "DialogReturnKey.h"
#include "ElidedLabel.h"
#include "FilePathEdit.h"
#include "FlowLayout.h"
#include "IconLabel.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "ModelessDialog.h"
#include "ReportTable.h"
#include "ScreenRoom.h"
#include "SecondaryTextDelegate.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHideEvent>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSpinBox>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableView>
#include <QTextBoundaryFinder>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <utility>

namespace neverd::gui {
namespace {
namespace limits = ::neverd::limits::gui;
QString progressLabel(const QString &Phase) {
  if (Phase.startsWith("edit:")) {
    const char *Label =
        QT_TRANSLATE_NOOP("ComparisonDialog", "Preparing comparison edit");
    if (Phase == "edit:measure")
      Label =
          QT_TRANSLATE_NOOP("ComparisonDialog", "Updating affected functions");
    else if (Phase == "edit:publish")
      Label = QT_TRANSLATE_NOOP("ComparisonDialog", "Applying comparison edit");
    return QCoreApplication::translate("ComparisonDialog", Label);
  }
  if (Phase.startsWith("restore:")) {
    const char *Label =
        QT_TRANSLATE_NOOP("ComparisonDialog", "Checking saved evidence");
    if (Phase == "restore:read" || Phase == "restore:scan")
      Label = QT_TRANSLATE_NOOP("ComparisonDialog", "Reading saved comparison");
    else if (Phase == "restore:settings" || Phase == "restore:parse" ||
             Phase == "restore:records")
      Label =
          QT_TRANSLATE_NOOP("ComparisonDialog", "Checking saved comparison");
    else if (Phase == "restore:measure")
      Label = QT_TRANSLATE_NOOP("ComparisonDialog",
                                "Recomputing saved measurements");
    else if (Phase == "restore:publish")
      Label = QT_TRANSLATE_NOOP("ComparisonDialog", "Restoring comparison");
    return QCoreApplication::translate("ComparisonDialog", Label);
  }
  const auto Step = Phase.section(':', -1);
  const std::pair<const char *, const char *> Labels[] = {
      {"load", QT_TRANSLATE_NOOP("ComparisonDialog", "Loading input")},
      {"project-open",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Opening saved project")},
      {"project-files",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Reading saved project settings")},
      {"project-unpack",
       QT_TRANSLATE_NOOP("ComparisonDialog",
                         "Unpacking and checking saved input")},
      {"project-apply",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Applying saved analysis")},
      {"image", QT_TRANSLATE_NOOP("ComparisonDialog", "Loading input")},
      {"identify",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Identifying file format")},
      {"read", QT_TRANSLATE_NOOP("ComparisonDialog", "Reading file")},
      {"hash", QT_TRANSLATE_NOOP("ComparisonDialog", "Checking file identity")},
      {"copy", QT_TRANSLATE_NOOP("ComparisonDialog", "Preparing input bytes")},
      {"parse",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Reading format metadata")},
      {"load-discovery",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Finding function entries")},
      {"metadata",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Preparing image metadata")},
      {"platform",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Resolving calling convention")},
      {"debug", QT_TRANSLATE_NOOP("ComparisonDialog", "Reading debug symbols")},
      {"debug-apply",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Applying debug symbols")},
      {"ready", QT_TRANSLATE_NOOP("ComparisonDialog", "Input ready")},
      {"discovery",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Discovering functions")},
      {"decode", QT_TRANSLATE_NOOP("ComparisonDialog", "Reading instructions")},
      {"features",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Comparing function features")},
      {"exact",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Matching exact features")},
      {"context",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Comparing function context")},
      {"data-reference-context",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Comparing function context")},
      {"approximate",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Finding similar functions")},
      {"ambiguities",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Checking ambiguous matches")},
      {"measure",
       QT_TRANSLATE_NOOP("ComparisonDialog", "Measuring function changes")}};
  const auto Translate = [](const char *Text) {
    return QCoreApplication::translate("ComparisonDialog", Text);
  };
  QString Text =
      Translate(QT_TRANSLATE_NOOP("ComparisonDialog", "Comparing binaries"));
  for (const auto &[Token, Description] : Labels)
    if (Step == QLatin1String(Token)) {
      Text = Translate(Description);
      break;
    }
  if (Phase.startsWith("primary:"))
    return Translate(QT_TRANSLATE_NOOP("ComparisonDialog", "Primary: %1"))
        .arg(Text);
  if (Phase.startsWith("secondary:"))
    return Translate(QT_TRANSLATE_NOOP("ComparisonDialog", "Secondary: %1"))
        .arg(Text);
  return Text;
}
QLabel *label(QWidget *Parent, const QString &Text = {}) {
  auto *L = new QLabel(Text, Parent);
  L->setTextFormat(Qt::PlainText);
  L->setWordWrap(true);
  L->setTextInteractionFlags(Qt::TextSelectableByMouse |
                             Qt::TextSelectableByKeyboard);
  return L;
}
/// Keep each group together unless even a row of its own is too narrow
/// for the translated commands.
// A group without visible commands must take no space. Nested layouts
// also remeasure a translated button when it becomes the primary action.
FlowLayout *group(std::initializer_list<QPushButton *> Commands) {
  auto *Row = new FlowLayout;
  Row->setHorizontalSpacing(limits::kComparisonCommandSpacing);
  for (auto *Command : Commands)
    Row->addWidget(Command);
  return Row;
}
QString changeList(const QJsonArray &Rows) {
  QStringList Text;
  for (const auto &V : Rows)
    Text << V.toString();
  return Text.join(", ");
}

// A comparison always reads from the original on the left to its replacement
// on the right, even when the surrounding workbench commands are mirrored.
class InputPair final : public QWidget {
public:
  explicit InputPair(QWidget *Parent)
      : QWidget(Parent), Row(new QHBoxLayout(this)) {
    setLayoutDirection(Qt::LeftToRight);
    Row->setContentsMargins(0, 0, 0, 0);
    Row->setSpacing(limits::kPaneGutter);
  }
  void addPane(QWidget *Pane) {
    Pane->setLayoutDirection(parentWidget()->layoutDirection());
    Row->addWidget(Pane, 1);
  }
  QSize minimumSizeHint() const override {
    auto Hint = QWidget::minimumSizeHint();
    Hint.setWidth(paneWidth());
    return Hint;
  }

protected:
  bool event(QEvent *Event) override {
    // Showing the image base can change the required width without a resize.
    if (Event->type() == QEvent::Resize ||
        Event->type() == QEvent::LayoutRequest) {
      const auto Direction = width() < 2 * paneWidth() + Row->spacing()
                                 ? QBoxLayout::TopToBottom
                                 : QBoxLayout::LeftToRight;
      if (Direction != Row->direction())
        Row->setDirection(Direction);
    }
    return QWidget::event(Event);
  }
  void paintEvent(QPaintEvent *) override {
    QPainter Painter(this);
    const bool Across = Row->direction() == QBoxLayout::LeftToRight;
    fillDeviceLine(Painter,
                   Across ? QRect(width() / 2, 0, 1, height())
                          : QRect(0, height() / 2, width(), 1),
                   Across ? Qt::Vertical : Qt::Horizontal,
                   Theme::instance().chrome("Separator"));
  }

private:
  QBoxLayout *Row;
  int paneWidth() const {
    int Width = 0;
    for (int I = 0; I < Row->count(); ++I)
      Width = std::max(Width, Row->itemAt(I)->minimumSize().width());
    return Width;
  }
};

// Same visual hierarchy as the version comparison: role, then file name.
// Two builds often have the same name. Include just enough parent context
// to tell them apart, keeping the full path available without widening a pane.
struct FileHeading {
  IconLabel *Glyph = nullptr;
  ElidedLabel *Name = nullptr;
  FileHeading() = default;
  FileHeading(QVBoxLayout *Layout, QLabel *Side, bool Primary) {
    auto *Pane = Side->parentWidget();
    auto *Line = new QHBoxLayout;
    Glyph = new IconLabel(icon("file"), Pane);
    Line->addWidget(Glyph);
    Side->setProperty("comparisonSide", Primary ? "primary" : "secondary");
    Line->addWidget(Side);
    Name = new ElidedLabel(Pane);
    auto Font = Name->font();
    Font.setWeight(QFont::DemiBold);
    Name->setFont(Font);
    Name->setLayoutDirection(Qt::LeftToRight);
    if (Side->isRightToLeft())
      Name->setAlignment(Qt::AlignAbsolute | Qt::AlignRight | Qt::AlignVCenter);
    Line->addWidget(Name, 1);
    Layout->addLayout(Line);
  }
  // Result headings belong to the analysis, not the editable input boxes.
  void follow(ComparisonSession &Session, bool Primary) const {
    QObject::connect(&Session, &ComparisonSession::mappingChanged, Name,
                     [File = *this, Primary, &Session] {
                       const auto &Summary = Session.summary();
                       const auto A =
                           Summary["primary"].toObject()["path"].toString();
                       const auto B =
                           Summary["secondary"].toObject()["path"].toString();
                       File.setPath(Primary ? A : B, Primary ? B : A);
                     });
  }
  void setPath(const QString &Path, const QString &Other) const {
    const QFileInfo File(Path);
    Glyph->setIcon(fileIconForName(File));
    QString Text = File.fileName();
    if (Path != Other && Text == QFileInfo(Other).fileName()) {
      const auto Here = File.filePath(), There = QFileInfo(Other).filePath();
      qsizetype Start = 0;
      for (qsizetype I = 0;
           I < std::min(Here.size(), There.size()) && Here[I] == There[I]; ++I)
        if (Here[I] == '/')
          Start = I + 1;
      Text = Here.sliced(Start);
    }
    Name->setFullText(Text);
    Name->setToolTip(Qt::convertFromPlainText(leftToRight(Path)));
  }
};

QString changeMark(const QString &Kind) {
  if (Kind.isEmpty() || Kind == "identical")
    return {};
  if (Kind == "inserted")
    return "+";
  if (Kind == "deleted")
    return "−";
  if (Kind == "moved")
    return "↔";
  return Kind == "uncertain" ? "?" : "~";
}

// Keep ReportTable's hover, focus and high-contrast selection. The gutter
// uses the model's own change ink, plus a shape independent of color.
class InstructionCells final : public QStyledItemDelegate {
public:
  explicit InstructionCells(ReportTable *View)
      : QStyledItemDelegate(View), Table(View) {}
  void paint(QPainter *Painter, const QStyleOptionViewItem &Option,
             const QModelIndex &Index) const override {
    if (Index.column() == 2 || Index.column() == 4) {
      const auto Kind = Index.siblingAtColumn(3).data().toString();
      if (Kind == "constant" || Kind == "operand" || Kind == "replaced") {
        QStyleOptionViewItem Item(Option);
        initStyleOption(&Item, Index);
        const auto Other = Index.siblingAtColumn(Index.column() == 2 ? 4 : 2)
                               .data()
                               .toString();
        const auto &Here = Item.text;
        // Mark the visible difference, not the shared opcode and operands.
        // The worker owns the pairing and classification. Keep the model
        // text intact for copying, even when only the delta fits the cell.
        qsizetype Begin = 0, End = Here.size(), Tail = Other.size();
        while (Begin < End && Begin < Tail && Here[Begin] == Other[Begin])
          ++Begin;
        while (End > Begin && Tail > Begin &&
               Here[End - 1] == Other[Tail - 1]) {
          --End;
          --Tail;
        }
        if (Begin < End) {
          QTextBoundaryFinder Letters(QTextBoundaryFinder::Grapheme, Here);
          Letters.setPosition(Begin);
          if (!Letters.isAtBoundary())
            Begin = Letters.toPreviousBoundary();
          Letters.setPosition(End);
          if (!Letters.isAtBoundary())
            End = Letters.toNextBoundary();
          paintOccurrence(*Painter, Item, int(Begin), int(End - Begin));
          return;
        }
      }
    }
    QStyledItemDelegate::paint(Painter, Option, Index);
    // Native selection replaces the text color and the row tint. Leave a
    // narrow change mark inside the selection on the address side.
    if (Index.column() == 3) {
      const auto Ink = Index.data(Qt::ForegroundRole).value<QColor>();
      if (Ink.isValid())
        fillDeviceLine(*Painter,
                       QRect(Option.rect.left() + 1, Option.rect.top(), 2,
                             Option.rect.height()),
                       Qt::Vertical, Ink);
    }
  }

protected:
  void initStyleOption(QStyleOptionViewItem *Option,
                       const QModelIndex &Index) const override {
    Table->initCellStyle(*Option, Index);
    const auto &Colors = Theme::instance();
    if (Index.column() == 0 || Index.column() == 6)
      Option->palette.setColor(QPalette::Text,
                               Colors.color(ColorRole::HexAddress));
    if (Index.column() == 3) {
      Option->text =
          changeMark(static_cast<const ComparisonModel *>(Index.model())
                         ->row(Index.row())["kind"]
                         .toString());
      Option->displayAlignment = Qt::AlignCenter;
      Option->font.setBold(true);
    }
    if (!Colors.highContrast() && !(Option->state & QStyle::State_Selected) &&
        Option->backgroundBrush.style() == Qt::NoBrush) {
      auto Ink =
          Index.siblingAtColumn(3).data(Qt::ForegroundRole).value<QColor>();
      if (Ink.isValid()) {
        Ink.setAlphaF(0.09);
        Option->backgroundBrush = Ink;
      }
    }
  }

private:
  ReportTable *Table;
};

// Two views of one paged alignment. Each side keeps its own current column
// (including for Return on a callee); selection and scrolling follow the row.
class PairedListing final : public QSplitter {
public:
  PairedListing(ComparisonModel &Model, ComparisonSession &Session,
                QTabWidget *Tabs)
      : QSplitter(Qt::Horizontal, Tabs), Rows(Model) {
    setLayoutDirection(Qt::LeftToRight);
    setChildrenCollapsible(false);
    setHandleWidth(limits::kPaneGutter);
    for (int I = 0; I < 2; ++I) {
      auto *Pane = new QWidget(this);
      auto *Layout = new QVBoxLayout(Pane);
      // The side badge already has vertical padding. Keep its two lines
      // of chrome tight to the listing, including with tall fallback fonts.
      Layout->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
      Layout->setSpacing(limits::kComparisonCommandSpacing);
      const auto Side = I ? ComparisonDialog::tr("Secondary")
                          : ComparisonDialog::tr("Primary");
      const FileHeading File(Layout, new QLabel(Side, Pane), I == 0);
      File.Name->setObjectName(I ? "comparisonSecondaryFile"
                                 : "comparisonPrimaryFile");
      File.follow(Session, I == 0);
      auto *View = new ReportTable(Pane, &Rows,
                                   I ? "comparisonSecondaryInstructions"
                                     : "comparisonInstructions");
      Views[I] = View;
      View->setAccessibleName(
          Rows.headerData(I ? 4 : 2, Qt::Horizontal, Qt::DisplayRole)
              .toString());
      View->setItemDelegate(new InstructionCells(View));
      View->setAlternatingRowColors(false);
      View->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
      View->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
      auto *Header = View->horizontalHeader();
      Header->hide();
      Header->setSectionResizeMode(QHeaderView::Fixed);
      Header->setMinimumSectionSize(0);
      for (int C = 0; C < Rows.columnCount(); ++C)
        View->setColumnHidden(C,
                              C != 3 && C != (I ? 6 : 0) && C != (I ? 4 : 2));
      Header->moveSection(Header->visualIndex(3), 0);
      Header->moveSection(Header->visualIndex(I ? 6 : 0), 1);
      Header->setSectionResizeMode(I ? 4 : 2, QHeaderView::Stretch);
      Layout->addWidget(View, 1);
      auto *Foot = new QHBoxLayout;
      auto *Info = new ElidedLabel(Pane, Qt::ElideRight);
      Info->setObjectName(I ? "comparisonSecondaryBytes"
                            : "comparisonPrimaryBytes");
      Info->setProperty("statusLine", true);
      Info->setTextInteractionFlags(Qt::TextSelectableByMouse);
      Details[I] = Info;
      Foot->addWidget(Info, 1);
      auto *Copy = makeRowTool(Pane, icon("copy_text"));
      Copy->setObjectName(I ? "comparisonCopySecondary"
                            : "comparisonCopyPrimary");
      Copy->setToolTip(I ? ComparisonDialog::tr("Copy secondary instruction")
                         : ComparisonDialog::tr("Copy primary instruction"));
      Copy->setAccessibleName(Copy->toolTip());
      Copies[I] = Copy;
      Copy->setEnabled(false);
      Foot->addWidget(Copy);
      Layout->addLayout(Foot);
      auto *Shortcut = new QShortcut(QKeySequence::Copy, View);
      Shortcut->setContext(Qt::WidgetShortcut);
      connect(Shortcut, &QShortcut::activated, Copy, &QToolButton::click);
      connect(Copy, &QToolButton::clicked, this, [this, I] {
        const auto Current = Views[I]->currentIndex();
        const auto Address =
            Current.siblingAtColumn(I ? 6 : 0).data().toString();
        if (Address.isEmpty())
          return;
        const auto Bytes = Current.siblingAtColumn(I ? 5 : 1).data().toString();
        const auto Text = Current.siblingAtColumn(I ? 4 : 2).data().toString();
        Feedback.copy(Copies[I],
                      Address + '\t' + Bytes + '\t' + Text.trimmed());
      });
    }
    for (int I = 0; I < 2; ++I) {
      auto *Here = Views[I], *Other = Views[1 - I];
      connect(Here->verticalScrollBar(), &QScrollBar::valueChanged,
              Other->verticalScrollBar(), &QScrollBar::setValue);
      connect(Here->selectionModel(), &QItemSelectionModel::currentRowChanged,
              this, [this, Other, I](const QModelIndex &Index) {
                Feedback.reset();
                Remaining = 0;
                if (!Index.isValid() ||
                    Other->currentIndex().row() == Index.row())
                  return;
                Other->setCurrentIndex(Index.siblingAtColumn(I ? 2 : 4));
                describe();
              });
    }
    auto *Navigation = new QWidget(Tabs);
    Navigation->setObjectName("comparisonChangeNavigation");
    auto *Tools = new QHBoxLayout(Navigation);
    Tools->setContentsMargins(0, 0, 0, 0);
    Tools->setSpacing(0);
    for (int Step : {-1, 1}) {
      const bool Next = Step > 0;
      auto *Button = makeRowTool(Navigation, toolIcon(Next ? "down" : "up"));
      Button->setObjectName(Next ? "comparisonNextChange"
                                 : "comparisonPreviousChange");
      const auto Title = Next ? ComparisonDialog::tr("Next change")
                              : ComparisonDialog::tr("Previous change");
      const QKeySequence Keys = Next ? QKeySequence(Qt::Key_F8)
                                     : QKeySequence(Qt::SHIFT | Qt::Key_F8);
      Button->setToolTip(Title + "  " +
                         Keys.toString(QKeySequence::NativeText));
      Button->setAccessibleName(Title);
      Tools->addWidget(Button);
      auto *Shortcut = new QShortcut(Keys, this);
      Shortcut->setContext(Qt::WidgetWithChildrenShortcut);
      connect(Shortcut, &QShortcut::activated, Button, &QToolButton::click);
      connect(Button, &QToolButton::clicked, this, [this, Step] {
        Direction = Step;
        Cursor = Views[0]->currentIndex().row();
        Remaining = Rows.rowCount();
        advance();
      });
    }
    Tabs->setCornerWidget(Navigation);
    connect(Tabs, &QTabWidget::currentChanged, this, [this, Tabs, Navigation] {
      Navigation->setVisible(Tabs->currentWidget() == this);
      Remaining = 0;
    });
    Navigation->setEnabled(false);
    connect(&Rows, &ComparisonModel::failed, this, [this] { Remaining = 0; });
    connect(&Rows, &QAbstractItemModel::modelReset, this, [this, Navigation] {
      Feedback.reset();
      Navigation->setEnabled(false);
      Remaining = 0;
      AddressLength = 0;
      for (int I = 0; I < 2; ++I) {
        Details[I]->setFullText({});
        Copies[I]->setEnabled(false);
      }
    });
    connect(&Rows, &QAbstractItemModel::dataChanged, this,
            [this](const QModelIndex &First, const QModelIndex &Last) {
              const int Row = Views[0]->currentIndex().row();
              if (Row >= First.row() && Row <= Last.row())
                describe();
            });
    connect(
        &Rows, &ComparisonModel::pageReady, this,
        [this, Navigation](const QJsonObject &Page) {
          const auto Items = Page["rows"].toArray();
          const auto Before = AddressLength;
          int FirstChange = -1;
          for (int I = 0; I < Items.size(); ++I) {
            const auto Row = Items[I].toObject();
            for (const auto *Side : {"primary", "secondary"})
              AddressLength =
                  std::max(AddressLength,
                           Row[Side].toObject()["address"].toString().size());
            const auto Kind = Row["kind"].toString();
            if (FirstChange < 0 && isChange(Kind))
              FirstChange = I;
          }
          if (AddressLength != Before)
            fit();
          Navigation->setEnabled(FirstChange >= 0 ||
                                 Rows.rowCount() > Items.size());
          if (!Views[0]->currentIndex().isValid() && !Items.isEmpty())
            Views[0]->setCurrentIndex(Rows.index(std::max(FirstChange, 0), 2));
          if (Remaining)
            advance();
        });
    connect(&Theme::instance(), &Theme::changed, this, &PairedListing::fit);
    fit();
    setSizes(
        {limits::kComparisonInitialWidth, limits::kComparisonInitialWidth});
  }

  QTableView *view(int Side) const { return Views[Side]; }

protected:
  void hideEvent(QHideEvent *Event) override {
    Feedback.reset();
    QSplitter::hideEvent(Event);
  }

private:
  ComparisonModel &Rows;
  QTableView *Views[2];
  ElidedLabel *Details[2];
  QToolButton *Copies[2];
  CopyFeedback Feedback;
  qsizetype AddressLength = 0;
  int Direction = 0, Cursor = 0, Remaining = 0;

  static bool isChange(const QString &Kind) {
    return !Kind.isEmpty() && Kind != "identical" && Kind != "moved" &&
           Kind != "uncertain";
  }

  // Read through the existing bounded model, at most once around the
  // current alignment. An uncached page resumes the search on pageReady;
  // moving by hand or choosing another function cancels it.
  void advance() {
    while (Remaining > 0) {
      const int Count = Rows.rowCount();
      const int Next = (Cursor + Direction + Count) % Count;
      const auto Entry = Rows.row(Next);
      if (Entry.isEmpty())
        return;
      --Remaining;
      Cursor = Next;
      if (isChange(Entry["kind"].toString())) {
        Remaining = 0;
        const auto Index = Rows.index(Next, 2);
        Views[0]->setCurrentIndex(Index);
        Views[0]->scrollTo(Index, QAbstractItemView::PositionAtCenter);
        return;
      }
    }
  }

  void fit() {
    const QFontMetrics Metrics(Theme::instance().codeFont());
    const int Digit = Metrics.horizontalAdvance('0');
    for (int I = 0; I < 2; ++I) {
      auto *View = Views[I];
      View->verticalHeader()->setDefaultSectionSize(Metrics.height() + 8);
      View->setColumnWidth(3, 3 * Digit);
      View->setColumnWidth(I ? 6 : 0, int(AddressLength + 2) * Digit);
      View->viewport()->update();
    }
  }
  void describe() {
    const auto Index = Views[0]->currentIndex();
    const auto Kind = ComparisonModel::instructionChangeText(
        Rows.row(Index.row())["kind"].toString());
    for (int I = 0; I < 2; ++I) {
      const auto Bytes = Index.siblingAtColumn(I ? 5 : 1).data().toString();
      const auto Address = Index.siblingAtColumn(I ? 6 : 0).data().toString();
      Copies[I]->setEnabled(!Address.isEmpty());
      const auto Title =
          Rows.headerData(I ? 5 : 1, Qt::Horizontal, Qt::DisplayRole)
              .toString();
      Details[I]->setFullText(
          Address.isEmpty()
              ? QString{}
              : Kind + "  ·  " +
                    ComparisonModel::tr("%1: %2").arg(Title, Bytes));
    }
  }
};

// Before the side-by-side view would hide the detail controls behind a
// second horizontal scroll bar, put the same inventory above the details.
class DockedResults final : public QSplitter {
public:
  using QSplitter::QSplitter;

  QSize sizeHint() const override {
    // The workbench scroll area uses the form's preferred height for
    // its wrapping controls. Both tables already scroll independently.
    auto Size = QSplitter::sizeHint();
    Size.setHeight(minimumSizeHint().height());
    return Size;
  }

protected:
  void resizeEvent(QResizeEvent *Event) override {
    const auto *Review = static_cast<QScrollArea *>(widget(1));
    const int Needed = widget(0)->minimumSizeHint().width() + handleWidth() +
                       Review->widget()->minimumSizeHint().width();
    setOrientation(width() < Needed ? Qt::Vertical : Qt::Horizontal);
    QSplitter::resizeEvent(Event);
  }
};
} // namespace

// Keep the comparison and each review alive, but let only the visible page
// contribute to the dock's minimum size. In particular a long review must
// not leave scroll bars on the split listing when the reader goes back.
class ComparisonDialog::ReviewPages final : public QVBoxLayout {
public:
  explicit ReviewPages(ComparisonDialog &Owner)
      : QVBoxLayout(&Owner), Overview(new QWidget(&Owner)), Host(Owner) {
    namespace config = ::neverd::limits::gui_config;
    setContentsMargins(config::kChooserViewCommandRowMargins);
    setSpacing(config::kWorkbenchStyleDialogSpacing / 2);
    auto *Bar = new QHBoxLayout;
    Back = new QPushButton(ComparisonDialog::tr("Back"), &Owner);
    Back->setObjectName("comparisonReviewBack");
    styleCommandButton(*Back, Owner.isRightToLeft() ? "forward" : "back");
    Back->hide();
    Bar->addWidget(Back);
    Title = new ElidedLabel(&Owner);
    auto Font = Title->font();
    Font.setWeight(QFont::DemiBold);
    Title->setFont(Font);
    Title->hide();
    Bar->addWidget(Title, 1);
    addLayout(Bar);
    addWidget(Overview, 1);
    connect(Back, &QPushButton::clicked, this, [this] { back(); });
  }
  QWidget *Overview;
  QDialog *current() const {
    return Trail.isEmpty() ? nullptr : Trail.last().Page;
  }
  int heightForWidth(int Width) const override {
    if (!current())
      return QVBoxLayout::heightForWidth(Width);
    // The former windows have their own scrollable tables, too. Add room
    // for wrapped controls, not for a table's preferred number of rows.
    const auto Margins = contentsMargins();
    auto *Body = current()->layout();
    const int Wrapped = Body->totalMinimumHeightForWidth(
        Width - Margins.left() - Margins.right());
    return minimumSize().height() +
           std::max(0, Wrapped - Body->totalMinimumSize().height());
  }
  void open(QDialog *View, bool DiscardOnBack = false) {
    if (View == current())
      return;
    if (View->isWindow()) {
      // Adopt the existing controls before their first show. Keep the
      // session, the draft and the original filters, not a second copy.
      View->setSizeGripEnabled(false);
      View->setWindowFlags(Qt::Widget);
      View->setAttribute(Qt::WA_DeleteOnClose, false);
      View->setAttribute(Qt::WA_QuitOnClose, false);
      View->setMinimumSize(0, 0);
      View->layout()->setContentsMargins(0, 0, 0, 0);
      View->layout()->setSpacing(spacing());
      for (auto *Button : View->findChildren<QPushButton *>()) {
        Button->setAutoDefault(false);
        Button->setDefault(false);
      }
      addWidget(View, 1);
      connect(View, &QDialog::finished, this, [this, View] {
        if (current() == View)
          back();
      });
    }
    auto *From = current() ? current() : Overview;
    Trail.append({View, From->focusWidget(), DiscardOnBack});
    From->hide();
    present(View->focusWidget());
  }
  void back(bool ToComparison = false) {
    if (!current())
      return;
    current()->hide();
    const auto Focus = (ToComparison ? Trail.first() : Trail.last()).From;
    do {
      const auto Last = Trail.takeLast();
      if (Last.DiscardOnBack)
        Last.Page->deleteLater();
    } while (ToComparison && current());
    present(Focus);
  }

private:
  struct Visit {
    QDialog *Page;
    QPointer<QWidget> From;
    bool DiscardOnBack;
  };
  ComparisonDialog &Host;
  QPushButton *Back;
  ElidedLabel *Title;
  QList<Visit> Trail;
  void present(QWidget *Focus) {
    auto *Page = current();
    Back->setVisible(Page != nullptr);
    Title->setVisible(Page != nullptr);
    if (Page)
      Title->setFullText(
          Page->windowTitle().section(QChar(0x2014), 0, 0).trimmed());
    auto *Body = Page ? Page : Overview;
    Body->show();
    if (!Focus || !Body->isAncestorOf(Focus) || !Focus->isVisibleTo(Body) ||
        !Focus->isEnabled())
      Focus = Page ? static_cast<QWidget *>(Back) : Host.FunctionTable;
    Host.setFocusProxy(Focus);
    if (Host.isVisible())
      Focus->setFocus(Qt::OtherFocusReason);
  }
};

ComparisonDialog::ComparisonDialog(const QString &Worker,
                                   const QString &PrimaryPath, QWidget *Parent,
                                   ToolPlacement Placement)
    : WorkbenchTool(Parent, Placement), Session(Worker, this) {
  setObjectName("binaryComparison");
  setWindowTitle(tr("Binary comparison"));
  setWindowIcon(icon("compare"));
  if (!embedded()) {
    setWindowFlags((windowFlags() | Qt::WindowMinMaxButtonsHint) &
                   ~Qt::WindowContextHelpButtonHint);
    setSizeGripEnabled(true);
    resize(limits::kComparisonInitialWidth, limits::kComparisonInitialHeight);
    setMinimumSize(limits::kComparisonMinimumWidth,
                   limits::kComparisonMinimumHeight);
    const auto Geometry =
        QSettings().value("comparison/geometry").toByteArray();
    const bool Restored = !Geometry.isEmpty() && restoreGeometry(Geometry);
    if (screen()) {
      // The size it starts at leaves room around the window on a small screen;
      // a size the user chose keeps to the screen and no more.
      const QSize Available = screen()->availableGeometry().size();
      resize(Restored ? size().boundedTo(Available)
                      : fitToScreen(size(), Available));
    }
  }
  // Center the setup form in the saved window, then let the same controls
  // span the review area. Never replace the fields or move keyboard focus.
  if (embedded())
    Pages = new ReviewPages(*this);
  auto *Overview = Pages ? Pages->Overview : this;
  Frame = new QGridLayout(Overview);
  auto *Root = new QVBoxLayout;
  Frame->addLayout(Root, 1, 1);
  Frame->setColumnStretch(1, 4);
  // Give up the side gutters before shortening paths on small screens.
  namespace config = ::neverd::limits::gui_config;
  if (embedded()) {
    Frame->setContentsMargins(0, 0, 0, 0);
    Root->setSpacing(config::kWorkbenchStyleDialogSpacing / 2);
  } else {
    const int Inset =
        config::kWindowFrameShadowExtent + config::kWorkbenchStyleDialogMargin;
    Frame->setColumnMinimumWidth(1,
                                 limits::kComparisonMinimumWidth - 2 * Inset);
  }

  // The caption already names the command. Align the input requirements
  // with the form rather than repeating its title and symbol in the body.
  Setup = label(
      Overview,
      tr("Compare two x86, x64 or AArch64 inputs with the same architecture "
         "and ABI. Matching scores are heuristic."));
  Setup->setContentsMargins(0, 0, 0, config::kWorkbenchStyleDialogSpacing);
  Root->addWidget(Setup);

  auto *Inputs = embedded() ? nullptr : new QGridLayout;
  auto *InputArea = embedded() ? new InputPair(Overview) : nullptr;
  FileHeading Headings[2];
  if (Inputs)
    Inputs->setSpacing(limits::kComparisonCommandGroupSpacing);
  const auto InputChanged = [this] {
    disconnect(StartAfterHello);
    update();
  };
  for (int I = 0; I < 2; ++I) {
    const auto Name = I ? tr("Secondary") : tr("Primary");
    auto *Label = new QLabel(Name, Overview);
    const auto Prompt = tr("Select %1 input").arg(Name);
    auto *Path = new FilePathEdit(tr("Browse…"), Prompt, Overview);
    Paths[I] = Path;
    Path->setObjectName(I ? "comparisonSecondary" : "comparisonPrimary");
    Path->setPlaceholderText(I ? tr("New binary or saved project")
                               : tr("Original binary or saved project"));
    Path->setToolTip(
        tr("Select a binary or an NDDB saved project. Saved projects use their "
           "stored load settings and a private working copy."));
    Label->setBuddy(Path);
    Loaders[I] = new QComboBox(Overview);
    Loaders[I]->setObjectName(I ? "secondaryLoader" : "primaryLoader");
    Loaders[I]->addItem(tr("Auto format"), "");
    Loaders[I]->addItem(tr("Raw x64"), "x86_64");
    Loaders[I]->addItem(tr("Raw x86"), "x86");
    Loaders[I]->addItem(tr("Raw AArch64"), "aarch64");
    Loaders[I]->setAccessibleName(Name + tr(" input format"));
    Bases[I] = new QLineEdit("0x0", Overview);
    Bases[I]->setObjectName(I ? "secondaryBase" : "primaryBase");
    Bases[I]->setPlaceholderText(tr("Image base"));
    Bases[I]->setAccessibleName(Name + tr(" image base"));
    Bases[I]->setVisible(false);
    if (InputArea) {
      auto *Pane = new QWidget(InputArea);
      InputArea->addPane(Pane);
      auto *Column = new QVBoxLayout(Pane);
      Column->setContentsMargins(0, 0, 0, 0);
      Label->setParent(Pane);
      Headings[I] = FileHeading(Column, Label, I == 0);
      Column->addWidget(Path);
      auto *Options = new QHBoxLayout;
      Options->addWidget(Loaders[I]);
      Bases[I]->setLayoutDirection(Qt::LeftToRight);
      Options->addWidget(Bases[I], 1);
      Column->addLayout(Options);
    } else {
      Inputs->addWidget(Label, I, 0);
      Inputs->addWidget(Path, I, 1);
      Inputs->addWidget(Loaders[I], I, 2);
      Inputs->addWidget(Bases[I], I, 3);
    }
    connect(Path->Browse, &QToolButton::clicked, this, [this, Path, Prompt] {
      const auto Selected =
          QFileDialog::getOpenFileName(this, Prompt, Path->text());
      if (!Selected.isEmpty())
        Path->setText(Selected);
    });
    if (I == 0)
      Path->setText(PrimaryPath);
    connect(Path, &QLineEdit::textChanged, this, InputChanged);
    connect(Bases[I], &QLineEdit::textChanged, this, InputChanged);
    connect(Loaders[I], &QComboBox::currentIndexChanged, this,
            [this, I, InputChanged](int Index) {
              Bases[I]->setVisible(Index != 0);
              InputChanged();
            });
  }
  if (InputArea) {
    const auto UpdateNames = [this, Headings] {
      for (int I = 0; I < 2; ++I)
        Headings[I].setPath(Paths[I]->text(), Paths[1 - I]->text());
    };
    UpdateNames();
    for (auto *Path : Paths)
      connect(Path, &QLineEdit::textChanged, InputArea, UpdateNames);
    Root->addWidget(InputArea);
  } else {
    Inputs->setColumnStretch(1, 1);
    Root->addLayout(Inputs);
  }

  // A report is not a substitute for either original input. Keep its full
  // path available while the reader fills in the paths and load settings.
  auto *RestoreRow = new QHBoxLayout;
  RestorePath = new QLineEdit(Overview);
  RestorePath->setObjectName("comparisonRestorePath");
  RestorePath->setAccessibleName(tr("Reopen comparison"));
  RestorePath->setReadOnly(true);
  RestorePath->setLayoutDirection(Qt::LeftToRight);
  ClearRestore = new QPushButton(icon("cancel"), tr("Cancel"), Overview);
  ClearRestore->setObjectName("comparisonClearRestore");
  ClearRestore->setFlat(true);
  RestoreRow->addWidget(RestorePath, 1);
  RestoreRow->addWidget(ClearRestore);
  Root->addLayout(RestoreRow);
  connect(ClearRestore, &QPushButton::clicked, this, [this] {
    RestorePath->clear();
    update();
    Paths[Paths[0]->text().isEmpty() ? 0 : 1]->setFocus();
  });

  auto *Actions = new FlowLayout;
  Actions->setHorizontalSpacing(limits::kComparisonCommandGroupSpacing);
  Start = new QPushButton(tr("Compare"), Overview);
  Start->setObjectName("comparisonStart");
  Cancel = new QPushButton(icon("cancel"), tr("Cancel"), Overview);
  Cancel->setObjectName("comparisonCancel");
  Reopen = new QPushButton(toolIcon("open"), tr("Reopen…"), Overview);
  Reopen->setObjectName("comparisonReopen");
  Reopen->setToolTip(
      tr("Select both inputs and their original settings, then reopen a saved "
         "comparison. Input hashes and analysis revisions are checked."));
  Save = new QPushButton(toolIcon("save"), tr("Save / export…"), Overview);
  Save->setObjectName("comparisonSave");
  Regions = new QPushButton(icon("subviews"), tr("Regions…"), Overview);
  Regions->setObjectName("comparisonRegionReview");
  Regions->setToolTip(
      tr("Inspect overlapping region and transformation hypotheses. Enable "
         "analysis in Settings before comparing."));
  auto *RegionMenu = new QMenu(Regions);
  Regions->setMenu(RegionMenu);
  for (const auto &[Name, SSA] :
       {std::pair{tr("Native instruction regions…"), false},
        {tr("SSA dependency regions…"), true}})
    connect(RegionMenu->addAction(Name), &QAction::triggered, this,
            [this, SSA] {
              auto &View = SSA ? FlowRegionsView : RegionsView;
              if (!View) {
                View = new ComparisonRegionsDialog(Session, this, SSA);
                connect(View, &ComparisonRegionsDialog::inspectCallContext,
                        this, &ComparisonDialog::showImpact);
                connect(View, &ComparisonRegionsDialog::inspectFunction, this,
                        &ComparisonDialog::inspectFunction);
              }
              showReview(View);
            });
  DataFlow = new QPushButton(icon("graph"), tr("Dependencies…"), Overview);
  DataFlow->setObjectName("comparisonFlowReview");
  connect(DataFlow, &QPushButton::clicked, this, [this] {
    if (!FlowView) {
      FlowView = new ComparisonFlowDialog(Session, this);
      connect(FlowView, &ComparisonFlowDialog::inspectFunction, this,
              &ComparisonDialog::inspectFunction);
    }
    showReview(FlowView);
  });
  auto *SettingsButton = new QToolButton(Overview);
  SettingsButton->setObjectName("comparisonSettings");
  SettingsButton->setText(tr("Settings"));
  SettingsButton->setCheckable(true);
  // The disclosure of the panel below, which the bare word did not look like
  // among the buttons of the row: its chevron points to the end of the line
  // while the panel is closed and down while it is open, as the Pathfinder's
  // panels' do.
  SettingsButton->setProperty("glyphToggle", true);
  SettingsButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  const auto Disclose = [](QToolButton *Button) {
    const auto Update = [Button](bool Open) {
      Button->setArrowType(Open                      ? Qt::DownArrow
                           : Button->isRightToLeft() ? Qt::LeftArrow
                                                     : Qt::RightArrow);
    };
    Update(Button->isChecked());
    connect(Button, &QToolButton::toggled, Button, Update);
  };
  Disclose(SettingsButton);
  // Until a comparison exists, Compare is the dialog's default action: it
  // takes the accent, and Return starts it (update).  Afterwards it gives up
  // the key and keeps the accent, as the window's main action: no window is
  // left without one.  It stands with Cancel, apart from the commands on a
  // comparison and from Settings, and the row wraps by those groups where
  // the window is narrow.
  if (!embedded())
    Start->setDefault(true);
  showAsMainAction(*Start);
  for (auto *Command : {Cancel, Reopen, Save, Regions, DataFlow})
    Command->setFlat(true);
  Actions->addLayout(group({Start, Cancel}));
  if (InputArea) {
    InputsToggle = new QToolButton(Overview);
    InputsToggle->setObjectName("comparisonInputs");
    InputsToggle->setText(tr("Inputs"));
    InputsToggle->setProperty("glyphToggle", true);
    InputsToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    InputsToggle->setCheckable(true);
    InputsToggle->setChecked(true);
    Disclose(InputsToggle);
    connect(InputsToggle, &QToolButton::toggled, this,
            [this, InputArea, SettingsButton](bool Open) {
              if (!Open)
                SettingsButton->setChecked(false);
              InputArea->setVisible(Open);
              Reopen->setVisible(Open);
              SettingsButton->setVisible(Open);
              setFocusProxy(Open ? static_cast<QWidget *>(Paths[0])
                                 : static_cast<QWidget *>(FunctionTable));
            });
    Actions->addWidget(InputsToggle);
    // Swap the complete input, not just the two filenames. A comparison
    // already on screen keeps its original legend until the next run.
    SwapInputs = new QPushButton(tr("Swap sides"), Overview);
    SwapInputs->setObjectName("comparisonSwap");
    styleCommandButton(*SwapInputs, toolIcon("lineage"));
    Actions->addWidget(SwapInputs);
    connect(InputsToggle, &QToolButton::toggled, SwapInputs,
            &QWidget::setVisible);
    connect(SwapInputs, &QPushButton::clicked, this, [this] {
      const auto First = Paths[0]->text();
      const auto Base = Bases[0]->text();
      const auto Loader = Loaders[0]->currentIndex();
      Paths[0]->setText(Paths[1]->text());
      Paths[1]->setText(First);
      Bases[0]->setText(Bases[1]->text());
      Bases[1]->setText(Base);
      Loaders[0]->setCurrentIndex(Loaders[1]->currentIndex());
      Loaders[1]->setCurrentIndex(Loader);
    });
  }
  Actions->addLayout(group({Reopen, Save}));
  if (!embedded())
    Actions->addLayout(group({Regions, DataFlow}));
  Actions->addWidget(SettingsButton);
  Root->addLayout(Actions);
  auto *Settings = new QWidget(Overview);
  Names = new QCheckBox(tr("Use symbol names"), Settings);
  Names->setChecked(true);
  AnalyzeRegions = new QCheckBox(tr("Region hypotheses"), Settings);
  AnalyzeRegions->setObjectName("comparisonAnalyzeRegions");
  AnalyzeRegions->setToolTip(
      tr("Bounded native instruction-run analysis for split, merge, inline and "
         "clone hypotheses. This does not validate behavior."));
  RegionCalls = new QCheckBox(tr("Include matched calls"), Settings);
  RegionCalls->setObjectName("comparisonRegionCalls");
  RegionCalls->setToolTip(
      tr("Extend shared regions across direct calls whose targets are paired. "
         "Results depend on the current function pairs and are recomputed when "
         "pairs change. This does not validate call behavior."));
  connect(RegionCalls, &QCheckBox::toggled, this, [this](bool Checked) {
    if (Checked)
      AnalyzeRegions->setChecked(true);
  });
  connect(AnalyzeRegions, &QCheckBox::toggled, this, [this](bool Checked) {
    if (!Checked)
      RegionCalls->setChecked(false);
  });
  AnalyzeDataFlow = new QCheckBox(tr("Dependency evidence"), Settings);
  AnalyzeDataFlow->setObjectName("comparisonAnalyzeDataFlow");
  FlowProfile = new QComboBox(Settings);
  FlowProfile->setObjectName("comparisonFlowProfile");
  FlowProfile->setAccessibleName(tr("SSA representation"));
  FlowProfile->addItem(tr("Original SSA"),
                       ::neverd::limits::diff::kMedSSAProfile);
  FlowProfile->addItem(tr("Optimized SSA"),
                       ::neverd::limits::diff::kLLVMSSAProfile);
  FlowProfile->addItem(tr("Optimized SSA with parameter views"),
                       ::neverd::limits::diff::kLLVMParameterSSAProfile);
  FlowProfile->addItem(tr("Optimized SSA with loop analysis"),
                       ::neverd::limits::diff::kLLVMProgressSSAProfile);
  FlowProfile->addItem(
      tr("Optimized SSA with multi-block loop analysis"),
      ::neverd::limits::diff::kLLVMMultiBlockProgressSSAProfile);
  FlowProfile->addItem(tr("Optimized SSA with nested loop analysis"),
                       ::neverd::limits::diff::kLLVMNestedProgressSSAProfile);
  FlowProfile->addItem(tr("Optimized SSA with branching loop analysis"),
                       ::neverd::limits::diff::kLLVMBranchProgressSSAProfile);
  FlowProfile->addItem(tr("Optimized SSA with wrapping loop analysis"),
                       ::neverd::limits::diff::kLLVMModularProgressSSAProfile);
  FlowProfile->addItem(
      tr("Optimized SSA with parameter-bound loop analysis"),
      ::neverd::limits::diff::kLLVMParameterBoundProgressSSAProfile);
  FlowProfile->addItem(
      tr("Optimized SSA with expression-bound loop analysis"),
      ::neverd::limits::diff::kLLVMInvariantBoundProgressSSAProfile);
  FlowProfile->setEnabled(false);
  FlowProfile->setToolTip(
      tr("Optimized SSA reduces compiler scaffolding for comparison. Functions "
         "outside its supported scope remain listed with a reason.") +
      '\n' +
      tr("Parameter views compare the low 32 bits of eligible 64-bit native "
         "parameters. Original widths and sources remain available for "
         "review.") +
      '\n' +
      tr("Loop analysis proves return progress where supported before "
         "comparing "
         "computations. It includes parameter views and preserves unproved "
         "loop contracts."));
  AnalyzeFlowRegions = new QCheckBox(tr("SSA region hypotheses"), Settings);
  AnalyzeFlowRegions->setObjectName("comparisonAnalyzeFlowRegions");
  AnalyzeFlowRegions->setToolTip(
      tr("Index and verify finite dependency neighborhoods across functions. "
         "Includes dependency evidence."));
  FlowFragments = new QCheckBox(tr("Shared SSA fragments"), Settings);
  FlowFragments->setObjectName("comparisonFlowFragments");
  FlowFragments->setToolTip(
      tr("Find shared computations across changed dependencies. External input "
         "producers remain unverified. Includes SSA region hypotheses."));
  connect(FlowFragments, &QCheckBox::toggled, this, [this](bool On) {
    if (On)
      AnalyzeFlowRegions->setChecked(true);
  });
  connect(AnalyzeFlowRegions, &QCheckBox::toggled, this, [this](bool On) {
    if (On)
      AnalyzeDataFlow->setChecked(true);
    else
      FlowFragments->setChecked(false);
  });
  connect(AnalyzeDataFlow, &QCheckBox::toggled, this, [this](bool On) {
    FlowProfile->setEnabled(On);
    if (!On)
      AnalyzeFlowRegions->setChecked(false);
  });
  AnalyzeDataFlow->setToolTip(
      tr("Capture bounded SSA observations in address order. Pipeline "
         "cancellation is checked between functions. See Dependencies for "
         "omitted and unsupported functions."));
  FlowFunctions = new QSpinBox(Settings);
  FlowFunctions->setRange(1, ::neverd::limits::diff::kMaxFlowFunctions);
  FlowFunctions->setValue(::neverd::limits::diff::kDefaultFlowFunctions);
  FlowFunctions->setAccessibleName(
      tr("Maximum dependency functions per input"));
  Threshold = new QDoubleSpinBox(Settings);
  Threshold->setRange(0, 1);
  Threshold->setSingleStep(0.05);
  Threshold->setValue(::neverd::limits::diff::kDefaultMinimumSimilarity);
  Threshold->setAccessibleName(tr("Minimum similarity"));
  Timeout = new QSpinBox(Settings);
  Timeout->setRange(
      0, int(::neverd::limits::diff::kMaxTimeoutMilliseconds / 1000));
  Timeout->setSuffix(tr(" s"));
  Timeout->setSpecialValueText(tr("No deadline"));
  Timeout->setAccessibleName(tr("Comparison deadline"));
  auto *ThresholdLabel = new QLabel(tr("Minimum similarity"), Settings);
  auto *TimeoutLabel = new QLabel(tr("Deadline"), Settings);
  auto *FunctionsLabel = new QLabel(tr("Functions per input"), Settings);
  auto *ProfileLabel = new QLabel(tr("SSA representation"), Settings);
  ProfileLabel->setBuddy(FlowProfile);
  if (embedded()) {
    auto *Options = new QVBoxLayout(Settings);
    Options->setContentsMargins(0, 0, 0, 0);
    auto *Checks = new FlowLayout;
    Checks->setHorizontalSpacing(limits::kComparisonCommandGroupSpacing);
    for (auto *Box : {Names, AnalyzeRegions, RegionCalls, AnalyzeDataFlow,
                      AnalyzeFlowRegions, FlowFragments})
      Checks->addWidget(Box);
    Options->addLayout(Checks);
    auto *Values = new FlowLayout;
    Values->setHorizontalSpacing(limits::kComparisonCommandGroupSpacing);
    const auto Pair = [Values](QLabel *Name, QWidget *Control) {
      auto *Row = new QHBoxLayout;
      Name->setBuddy(Control);
      Row->addWidget(Name);
      Row->addWidget(Control);
      Values->addLayout(Row);
    };
    Pair(ThresholdLabel, Threshold);
    Pair(TimeoutLabel, Timeout);
    Pair(FunctionsLabel, FlowFunctions);
    Options->addLayout(Values);
    auto *Representation = new QHBoxLayout;
    FlowProfile->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    Representation->addWidget(ProfileLabel);
    Representation->addWidget(FlowProfile, 1);
    Options->addLayout(Representation);
  } else {
    auto *SettingsLayout = new QGridLayout(Settings);
    SettingsLayout->setContentsMargins(0, 0, 0, 0);
    SettingsLayout->addWidget(Names, 0, 0);
    SettingsLayout->addWidget(AnalyzeRegions, 0, 1);
    SettingsLayout->addWidget(ThresholdLabel, 0, 2);
    SettingsLayout->addWidget(Threshold, 0, 3);
    SettingsLayout->addWidget(TimeoutLabel, 0, 4);
    SettingsLayout->addWidget(Timeout, 0, 5);
    SettingsLayout->addWidget(RegionCalls, 1, 1, 1, 3);
    SettingsLayout->addWidget(AnalyzeDataFlow, 2, 0);
    SettingsLayout->addWidget(FunctionsLabel, 2, 1);
    SettingsLayout->addWidget(FlowFunctions, 2, 2);
    SettingsLayout->addWidget(AnalyzeFlowRegions, 2, 3, 1, 3);
    SettingsLayout->addWidget(ProfileLabel, 3, 0);
    SettingsLayout->addWidget(FlowProfile, 3, 1, 1, 3);
    SettingsLayout->addWidget(FlowFragments, 3, 4, 1, 2);
    SettingsLayout->setColumnStretch(6, 1);
  }
  Settings->setVisible(false);
  Root->addWidget(Settings);
  connect(SettingsButton, &QToolButton::toggled, Settings,
          &QWidget::setVisible);

  Summary = label(Overview);
  Summary->setObjectName("comparisonSummary");
  if (Pages) {
    auto *Context = new QHBoxLayout;
    Context->setSpacing(limits::kPaneGutter);
    // A wrapping label prefers a few short lines. Share the row instead
    // of giving all the spare width to the function name.
    Context->addWidget(Summary, 3);
    FunctionTitle = new ElidedLabel(Overview);
    if (Overview->isRightToLeft())
      FunctionTitle->setAlignment(Qt::AlignAbsolute | Qt::AlignRight |
                                  Qt::AlignVCenter);
    Context->addWidget(FunctionTitle, 1);
    Root->addLayout(Context);
  } else
    Root->addWidget(Summary);
  auto *Split = embedded() ? new DockedResults(Overview) : new QSplitter(this);
  Results = Split;
  Root->addWidget(Split, 1);
  auto *Inventory = new QWidget(Split);
  auto *InventoryLayout = new QVBoxLayout(Inventory);
  InventoryLayout->setContentsMargins(0, 0, 0, 0);
  auto *Filters = new FlowLayout;
  Side = new QComboBox(Inventory);
  Side->addItem(tr("Primary"), "primary");
  Side->addItem(tr("Secondary"), "secondary");
  Side->setAccessibleName(tr("Inventory side"));
  Kind = new QComboBox(Inventory);
  Kind->setObjectName("comparisonFilter");
  Kind->setAccessibleName(tr("Function state"));
  for (const auto &[Name, Key] : {std::pair{tr("All functions"), "all"},
                                  {tr("Changed"), "changed"},
                                  {tr("Uncertain"), "uncertain"},
                                  {tr("Matched"), "matched"},
                                  {tr("Ambiguous"), "ambiguous"},
                                  {tr("Unmatched"), "unmatched"}})
    Kind->addItem(Name, Key);
  Filters->addWidget(Side);
  Kind->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  Filters->addWidget(Kind);
  InventoryLayout->addLayout(Filters);
  Search = makeFilterEdit(Inventory);
  Search->setObjectName("comparisonSearch");
  Search->setPlaceholderText(tr("Filter by name or address"));
  Search->setAccessibleName(tr("Filter functions"));
  InventoryLayout->addWidget(Search);
  Functions =
      new ComparisonModel(Session, ComparisonModel::Kind::Functions, this);
  auto *List =
      new ReportTable(Inventory, Functions, "comparisonFunctions", {1});
  FunctionTable = List;
  FunctionTable->setSortingEnabled(true);
  FunctionTable->horizontalHeader()->setSectionResizeMode(
      QHeaderView::Interactive);
  FunctionTable->setColumnHidden(0, true);
  FunctionTable->setColumnHidden(2, true);
  if (embedded()) {
    // Both scores remain in Evidence and in the header's column menu.
    FunctionTable->setColumnHidden(3, true);
    FunctionTable->setColumnHidden(4, true);
    navigateFromFilter(*Search, *FunctionTable);
  }
  auto *Columns = FunctionTable->horizontalHeader();
  Columns->ensurePolished();
  Columns->setDefaultSectionSize(85);
  for (int I : {3, 4, 5})
    Columns->resizeSection(I, std::max(Columns->defaultSectionSize(),
                                       Columns->sectionSizeHint(I)));
  Columns->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(Columns, &QHeaderView::customContextMenuRequested, this,
          [this, Columns, List](const QPoint &Position) {
            QMenu Menu(Columns);
            for (int I = 0; I < Functions->columnCount(); ++I) {
              auto *Action = Menu.addAction(
                  Functions->headerData(I, Qt::Horizontal, Qt::DisplayRole)
                      .toString());
              Action->setCheckable(true);
              Action->setChecked(!FunctionTable->isColumnHidden(I));
              connect(Action, &QAction::toggled, List, [List, I](bool Visible) {
                List->setColumnHidden(I, !Visible);
                List->fitText();
              });
            }
            Menu.exec(Columns->mapToGlobal(Position));
          });
  InventoryLayout->addWidget(FunctionTable, 1);
  // Keep the inventory in reach when the commands take several rows.
  // A horizontal splitter alone does not propagate their height for width.
  auto *Review = new QScrollArea(Split);
  Review->setObjectName("comparisonDetails");
  Review->setFrameShape(QFrame::NoFrame);
  Review->setWidgetResizable(true);
  Review->setFocusPolicy(Qt::NoFocus);
  auto *Details = new QWidget;
  auto *DetailsLayout = new QVBoxLayout(Details);
  DetailsLayout->setContentsMargins(0, 0, 0, 0);
  if (embedded())
    DetailsLayout->setSpacing(config::kWorkbenchStyleDialogSpacing / 2);
  if (!Pages) {
    FunctionTitle = label(Details);
    // In a separate window its title lines up with the inventory filters.
    FunctionTitle->setMinimumHeight(Side->sizeHint().height());
    DetailsLayout->addWidget(FunctionTitle);
  }
  setFunctionTitle(tr("Select a function to inspect its counterpart."));
  FunctionTitle->setObjectName("comparisonFunctionTitle");
  // The commands on the selected function and its pair, in groups along one
  // row that wraps: its counterpart, the mapping edits, their history, what
  // inspects the pair and what reviews it.  Until a comparison exists there
  // is no function to select, and the row stays away (update).
  PairCommands = new QWidget(Details);
  PairCommands->setObjectName("comparisonPairCommands");
  auto *Edits = new FlowLayout(PairCommands);
  Edits->setHorizontalSpacing(limits::kComparisonCommandGroupSpacing);
  Counterpart = new QPushButton(tr("Counterpart"), Details);
  Confirm = new QPushButton(tr("Confirm pair"), Details);
  Confirm->setObjectName("comparisonConfirmPair");
  Unmatch = new QPushButton(tr("Unmatch"), Details);
  Unmatch->setObjectName("comparisonUnmatch");
  Remap = new QPushButton(tr("Pair with…"), Details);
  Remap->setObjectName("comparisonPairWith");
  Undo = new QPushButton(tr("Undo"), Details);
  Undo->setObjectName("comparisonUndo");
  Redo = new QPushButton(tr("Redo"), Details);
  Redo->setObjectName("comparisonRedo");
  Impact = new QPushButton(tr("Call paths…"), Details);
  Impact->setObjectName("comparisonImpactReview");
  RetryDetail = new QPushButton(tr("Retry difference"), Details);
  RetryDetail->setObjectName("comparisonRetryDetail");
  RetryDetail->setToolTip(
      tr("Recompute a cancelled or timed-out function difference."));
  connect(RetryDetail, &QPushButton::clicked, this, [this] {
    selectFunction(SelectedSide, SelectedSide == "primary" ? PrimaryAddress
                                                           : SecondaryAddress);
  });
  Impact->setToolTip(
      tr("Trace observed callers, callees and entry points of this function."));
  connect(Impact, &QPushButton::clicked, this, [this] {
    showImpact(SelectedSide,
               SelectedSide == "primary" ? PrimaryAddress : SecondaryAddress);
  });
  Changes = new QPushButton(tr("Change review…"), Details);
  Changes->setObjectName("comparisonChangesReview");
  connect(Changes, &QPushButton::clicked, this, [this] {
    if (!ChangesView) {
      ChangesView = new ComparisonChangesDialog(Session, this);
      connect(ChangesView, &ComparisonChangesDialog::inspectFunction, this,
              &ComparisonDialog::inspectFunction);
      connect(ChangesView, &ComparisonChangesDialog::traceCalls, this,
              &ComparisonDialog::showImpact);
    }
    showReview(ChangesView);
    ChangesView->review(SelectedSide, SelectedSide == "primary"
                                          ? PrimaryAddress
                                          : SecondaryAddress);
  });
  Reviews = new QPushButton(tr("Analyst review…"), Details);
  Reviews->setObjectName("comparisonReviewHistory");
  Validate = new QPushButton(tr("Validate returns…"), Details);
  Validate->setObjectName("comparisonValidateReturns");
  connect(Validate, &QPushButton::clicked, this, [this] {
    if (!ValidationView)
      ValidationView = new ComparisonValidationDialog(Session, this);
    showReview(ValidationView);
    ValidationView->review(SelectedSide, SelectedSide == "primary"
                                             ? PrimaryAddress
                                             : SecondaryAddress);
  });
  connect(Reviews, &QPushButton::clicked, this, [this] {
    if (!ReviewView) {
      ReviewView = new ComparisonReviewDialog(Session, this);
      connect(ReviewView, &ComparisonReviewDialog::saveComparison, Save,
              &QPushButton::click);
    }
    showReview(ReviewView);
    ReviewView->review(SelectedSide, SelectedSide == "primary"
                                         ? PrimaryAddress
                                         : SecondaryAddress);
  });
  styleCommandButton(*Counterpart, "jump");
  styleCommandButton(*Confirm, "signatures");
  styleCommandButton(*Unmatch, "undefine");
  styleCommandButton(*Remap, toolIcon("link"));
  styleCommandButton(*Undo, toolIcon("undo"));
  styleCommandButton(*Redo, toolIcon("redo"));
  styleCommandButton(*Impact, "graph");
  styleCommandButton(*RetryDetail, toolIcon("refresh"));
  styleCommandButton(*Changes, "compare");
  styleCommandButton(*Reviews, "comment");
  styleCommandButton(*Validate, "extensions_tasks");
  if (embedded()) {
    // The buttons own availability and dispatch in both presentations. In
    // the dock, secondary commands live in two short, keyboard-ready menus.
    const auto MenuButton = [this](const QString &Title, const QString &Icon,
                                   std::initializer_list<QPushButton *> Items) {
      auto *Button = new QPushButton(Title, PairCommands);
      styleCommandButton(*Button, toolIcon(Icon));
      auto *Menu = new QMenu(Button);
      Button->setMenu(Menu);
      for (auto *Item : Items) {
        if (!Item) {
          Menu->addSeparator();
          continue;
        }
        Item->hide();
        auto *Action = Menu->addAction(Item->icon(), Item->text());
        Action->setObjectName(Item->objectName());
        Action->setToolTip(Item->toolTip());
        if (Item->menu())
          Action->setMenu(Item->menu());
        else
          connect(Action, &QAction::triggered, Item, &QPushButton::click);
        connect(Menu, &QMenu::aboutToShow, Item,
                [Action, Item] { Action->setEnabled(Item->isEnabled()); });
      }
      return Button;
    };
    auto *Pairing =
        MenuButton(tr("Pairing"), "link", {Confirm, Unmatch, Remap});
    Pairing->setObjectName("comparisonPairing");
    auto *ReviewMenu = MenuButton(
        tr("Review"), "extensions_tasks",
        {Changes, Reviews, Validate, Impact, nullptr, Regions, DataFlow});
    ReviewMenu->setObjectName("comparisonReviewMenu");
    Edits->addLayout(group({Counterpart, Pairing}));
    Edits->addLayout(group({Undo, Redo}));
    Edits->addLayout(group({ReviewMenu, RetryDetail}));
    Actions->addWidget(PairCommands);
  } else {
    Edits->addLayout(group({Counterpart}));
    Edits->addLayout(group({Confirm, Unmatch, Remap}));
    Edits->addLayout(group({Undo, Redo}));
    Edits->addLayout(group({Impact, RetryDetail}));
    Edits->addLayout(group({Changes, Reviews, Validate}));
    DetailsLayout->addWidget(PairCommands);
  }
  auto *Tabs = new QTabWidget(Details);
  Tabs->setElideMode(Qt::ElideRight);
  DetailsLayout->addWidget(Tabs, 1);
  Instructions =
      new ComparisonModel(Session, ComparisonModel::Kind::Instructions, this);
  auto *Listing =
      embedded() ? new PairedListing(*Instructions, Session, Tabs) : nullptr;
  if (Listing)
    InstructionTable = Listing->view(0);
  else {
    InstructionTable =
        new ReportTable(Tabs, Instructions, "comparisonInstructions", {4, 2});
    auto *Header = InstructionTable->horizontalHeader();
    Header->ensurePolished();
    const int AddressWidth =
        std::max({Header->defaultSectionSize(), Header->sectionSizeHint(0),
                  Header->sectionSizeHint(6)});
    for (int I : {0, 6})
      Header->resizeSection(I, AddressWidth);
    for (int I : {1, 5})
      Header->resizeSection(I, std::max(75, Header->sectionSizeHint(I)));
    Header->resizeSection(3, std::max(85, Header->sectionSizeHint(3)));
  }
  auto *Disassembly =
      Listing ? static_cast<QWidget *>(Listing) : InstructionTable;
  Tabs->addTab(Disassembly, icon("text_view"), tr("Disassembly"));
  auto *Graphs = new QWidget(Tabs);
  auto *GraphLayout = new QVBoxLayout(Graphs);
  GraphLayout->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
  auto *GraphHeader = new QHBoxLayout;
  auto *GraphStatus = label(
      Graphs,
      tr("Select blocks to follow their counterparts. %1wheel zooms.")
          .arg(QKeySequence(Qt::CTRL).toString(QKeySequence::NativeText)));
  auto *Fit = new QPushButton(tr("Fit graphs"), Graphs);
  styleCommandButton(*Fit, toolIcon("zoom_fit"));
  GraphHeader->addWidget(GraphStatus, 1);
  GraphHeader->addWidget(Fit);
  GraphLayout->addLayout(GraphHeader);
  auto *GraphSplit = new QSplitter(Graphs);
  if (embedded()) {
    GraphSplit->setLayoutDirection(Qt::LeftToRight);
    GraphSplit->setChildrenCollapsible(false);
  }
  GraphSplit->setHandleWidth(limits::kPaneGutter);
  const auto AddGraph = [&](const QString &Side, const QString &Title) {
    auto *Pane = new QWidget(GraphSplit);
    auto *Column = new QVBoxLayout(Pane);
    Column->setContentsMargins(0, 0, 0, 0);
    auto *Role = new QLabel(Title, Pane);
    if (embedded()) {
      const bool Primary = Side == "primary";
      const FileHeading File(Column, Role, Primary);
      File.Name->setObjectName(Primary ? "comparisonPrimaryGraphFile"
                                       : "comparisonSecondaryGraphFile");
      File.follow(Session, Primary);
    } else
      Column->addWidget(Role);
    auto *Graph = new ComparisonGraph(Session, Side, Pane);
    Column->addWidget(Graph, 1);
    return Graph;
  };
  PrimaryGraph = AddGraph("primary", tr("Primary"));
  SecondaryGraph = AddGraph("secondary", tr("Secondary"));
  GraphLayout->addWidget(GraphSplit, 1);
  Tabs->addTab(Graphs, icon("graph"), tr("Control flow"));
  connect(Fit, &QPushButton::clicked, PrimaryGraph, &ComparisonGraph::fit);
  connect(Fit, &QPushButton::clicked, SecondaryGraph, &ComparisonGraph::fit);
  connect(PrimaryGraph, &ComparisonGraph::blockSelected, this,
          [this](const auto &, const auto &Other) {
            SecondaryGraph->focusBlock(Other);
          });
  connect(SecondaryGraph, &ComparisonGraph::blockSelected, this,
          [this](const auto &, const auto &Other) {
            PrimaryGraph->focusBlock(Other);
          });
  for (auto *G : {PrimaryGraph, SecondaryGraph})
    connect(G, &ComparisonGraph::statusChanged, GraphStatus, &QLabel::setText);
  auto *EvidencePane = new QWidget(Tabs);
  auto *EvidenceLayout = new QVBoxLayout(EvidencePane);
  Evidence = new QPlainTextEdit(EvidencePane);
  Evidence->setObjectName("comparisonEvidence");
  Evidence->setAccessibleName(tr("Evidence"));
  Evidence->setReadOnly(true);
  Evidence->setFont(font());
  Evidence->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  Evidence->setPlaceholderText(tr("Matching evidence appears here."));
  EvidenceLayout->addWidget(Evidence);
  Tabs->addTab(EvidencePane, icon("extensions_tasks"), tr("Evidence"));
  Source = new ComparisonSourceView(Session, Tabs, embedded());
  if (embedded()) {
    // The source editor's six-line minimum and paging controls apply to
    // that page alone. They must not force the disassembly to scroll too.
    auto *Page = new QScrollArea(Tabs);
    Page->setFrameShape(QFrame::NoFrame);
    Page->setWidgetResizable(true);
    Page->setFocusPolicy(Qt::NoFocus);
    Page->setWidget(Source);
    Tabs->addTab(Page, icon("pseudocode"), tr("Pseudocode"));
  } else
    Tabs->addTab(Source, icon("pseudocode"), tr("Pseudocode"));
  connect(Source, &ComparisonSourceView::instructionSelected, this,
          [this, Tabs, Listing, Disassembly](const QString &Side, int Row) {
            const int Column = Side == "secondary" ? 6 : 0;
            const auto Index = Instructions->index(Row, Column);
            if (!Index.isValid())
              return;
            auto *Table =
                Listing ? Listing->view(Side == "secondary") : InstructionTable;
            Tabs->setCurrentWidget(Disassembly);
            Table->setCurrentIndex(Index);
            Table->scrollTo(Index, QAbstractItemView::PositionAtCenter);
            Table->setFocus();
          });
  Review->setWidget(Details);
  Split->setHandleWidth(limits::kPaneGutter);
  Split->setChildrenCollapsible(false);
  if (embedded()) {
    Split->setStretchFactor(1, 1);
    Split->setSizes(
        {std::max(Filters->sizeHint().width(),
                  Columns->sectionSize(5) + Columns->defaultSectionSize()),
         limits::kComparisonInitialWidth});
  } else {
    Split->setStretchFactor(0, 1);
    Split->setStretchFactor(1, 2);
    Split->setSizes({400, 850});
  }
  auto *Footer = new QHBoxLayout;
  Status = label(Overview, tr("Starting comparison worker…"));
  Status->setObjectName("comparisonStatus");
  Status->setProperty("statusLine", true);
  Progress = new QProgressBar(Overview);
  Progress->setTextVisible(false);
  Progress->setVisible(false);
  Footer->addWidget(Status, 1);
  if (embedded()) {
    AddToVersions = new QPushButton(tr("Add to version graph"), Overview);
    AddToVersions->setObjectName("comparisonAddToVersions");
    styleCommandButton(*AddToVersions, "lineage");
    AddToVersions->hide();
    connect(AddToVersions, &QPushButton::clicked, this,
            [this] { emit addToVersionsRequested(SavedPath); });
    Footer->addWidget(AddToVersions);
  }
  Footer->addWidget(Progress);
  Root->addLayout(Footer);

  // Keep the accent on Compare, not on each button the keyboard reaches.
  if (!embedded())
    for (auto *B : findChildren<QPushButton *>())
      B->setAutoDefault(false);
  connect(Start, &QPushButton::clicked, this, [this] { run(); });
  connect(Cancel, &QPushButton::clicked, &Session, &ComparisonSession::cancel);
  connect(Reopen, &QPushButton::clicked, this, [this] {
    if (!RestorePath->text().isEmpty()) {
      if (acceptsSelection())
        run(RestorePath->text());
      return;
    }
    const auto P = QFileDialog::getOpenFileName(
        this, tr("Reopen comparison"), SavedPath,
        tr("NeverD comparison (*.nddiff);;JSON (*.json)"));
    if (!P.isEmpty())
      run(P);
  });
  connect(Save, &QPushButton::clicked, this, [this] {
    const auto P = QFileDialog::getSaveFileName(
        this, tr("Save comparison"),
        SavedPath.isEmpty() ? "comparison.nddiff" : SavedPath,
        tr("NeverD comparison (*.nddiff)"));
    if (!P.isEmpty())
      Session.command("comparison_save", {{"path", P}});
  });
  connect(Undo, &QPushButton::clicked, this,
          [this] { Session.command("comparison_undo"); });
  connect(Redo, &QPushButton::clicked, this,
          [this] { Session.command("comparison_redo"); });
  connect(Confirm, &QPushButton::clicked, this, [this] { edit("confirm"); });
  connect(Unmatch, &QPushButton::clicked, this, [this] { edit("unmatch"); });
  connect(Remap, &QPushButton::clicked, this, [this] { edit("match"); });
  connect(Counterpart, &QPushButton::clicked, this, [this] {
    selectFunction(SelectedSide == "primary" ? "secondary" : "primary",
                   SelectedSide == "primary" ? SecondaryAddress
                                             : PrimaryAddress);
  });
  connect(FunctionTable->selectionModel(),
          &QItemSelectionModel::currentRowChanged, this,
          &ComparisonDialog::selectInventoryRow);
  if (embedded()) {
    // A new inventory, even an empty search, invalidates the old pair.
    connect(Functions, &QAbstractItemModel::modelReset, this, [this] {
      PendingFunction = false;
      if (!Functions->rowCount()) {
        clearPair();
        Instructions->clear();
        Source->setFunctions({}, {});
        setFunctionTitle(tr("Select a function to inspect its counterpart."));
        update();
      }
    });
    connect(Functions, &ComparisonModel::pageReady, this, [this] {
      if (!Functions->rowCount())
        setFunctionTitle(ComparisonCounterpartDialog::tr(
            "No functions match. Try another name or address."));
    });
    connect(Functions, &QAbstractItemModel::dataChanged, this,
            [this](const QModelIndex &First, const QModelIndex &Last) {
              if (PendingFunction) {
                selectInventoryRow();
                return;
              }
              if (First.row() || FunctionTable->currentIndex().isValid())
                return;
              // Prefer a changed pair with bodies, then another accepted
              // match. Consider only this page; never fetch the whole list.
              int Row = 0, Best = 0;
              for (int I = 0; I <= Last.row(); ++I) {
                const auto Item = Functions->row(I);
                const auto Evidence = Item["evidence"].toObject();
                if (Item["counterpart"].toObject().isEmpty())
                  continue;
                const int Rank = Evidence["identity_only"].toBool()      ? 1
                                 : Evidence["change_state"] == "changed" ? 3
                                                                         : 2;
                if (Rank > Best) {
                  Best = Rank;
                  Row = I;
                }
              }
              FunctionTable->setCurrentIndex(Functions->index(Row, 1));
            });
    connect(&Session, &ComparisonSession::changed, this, [this] {
      if (PendingFunction && !Session.busy())
        selectInventoryRow();
    });
  }
  const auto Follow = [this](QTableView *Table) {
    activateOnReturn(*Table);
    connect(Table, &QTableView::activated, this,
            [this, Table](const QModelIndex &I) {
              const auto R = Instructions->row(I.row());
              const bool Secondary =
                  embedded() ? Table != InstructionTable : I.column() > 3;
              const auto Operand =
                  R[Secondary ? "secondary" : "primary"].toObject();
              const auto Target = Operand["callee"].toString();
              if (!Target.isEmpty())
                selectFunction(Secondary ? "secondary" : "primary", Target);
            });
  };
  Follow(InstructionTable);
  if (Listing)
    Follow(Listing->view(1));
  connect(Instructions, &ComparisonModel::pageReady, this,
          &ComparisonDialog::showPage);
  for (auto *M : {Functions, Instructions})
    connect(M, &ComparisonModel::failed, Status, &QLabel::setText);
  Filter.setSingleShot(true);
  Filter.setInterval(limits::kChooserViewFilterDebounceMs);
  connect(Search, &QLineEdit::textChanged, this, [this] { Filter.start(); });
  connect(&Filter, &QTimer::timeout, this, &ComparisonDialog::inventory);
  connect(Side, &QComboBox::currentIndexChanged, this,
          &ComparisonDialog::inventory);
  connect(Kind, &QComboBox::currentIndexChanged, this,
          &ComparisonDialog::inventory);
  connect(&Session, &ComparisonSession::changed, this,
          &ComparisonDialog::update);
  connect(&Session, &ComparisonSession::mappingChanged, this, [this] {
    inventory();
    if (embedded())
      return;
    clearPair();
    Instructions->clear();
    setFunctionTitle(tr("Select a function to inspect its counterpart."));
  });
  connect(&Session, &ComparisonSession::failed, Status, &QLabel::setText);
  connect(&Session, &ComparisonSession::saved, this, [this](const auto &P) {
    SavedPath = P;
    SavedRevision = Session.revision();
    updateVersionLink();
    Status->setText(tr("Saved %1").arg(P));
  });
  connect(&Session, &ComparisonSession::progress, this, [this](const auto &P) {
    if (Session.cancelRequested())
      return;
    const auto Phase = P["phase"].toString();
    const auto Done = P["done"].toDouble();
    const auto Total = P["total"].toDouble();
    const bool Bytes = Phase.endsWith(":hash") || Phase.endsWith(":copy") ||
                       Phase == "restore:read" || Phase == "restore:scan" ||
                       Phase == "restore:parse";
    const auto Amount = [&](double Value) {
      return Bytes ? locale().formattedDataSize(qint64(Value))
                   : locale().toString(qulonglong(Value));
    };
    Status->setText(
        Total > 1 ? tr("%1  %2 / %3")
                        .arg(progressLabel(Phase), Amount(Done), Amount(Total))
                  : progressLabel(Phase));
    Progress->setRange(0, Total ? 1000 : 0);
    if (Total)
      Progress->setValue(int(P["done"].toDouble() * 1000 / Total));
  });
  auto *First = Paths[PrimaryPath.isEmpty() ? 0 : 1];
  if (embedded())
    setFocusProxy(First);
  else
    First->setFocus();
  update();
}

bool ComparisonDialog::acceptsSelection() {
  if (Session.busy() || Session.cancellable())
    return false;
  if (!Session.revision().isEmpty() && Session.revision() != SavedRevision) {
    Status->setText(tr("Save the current comparison before replacing it."));
    return false;
  }
  return true;
}

void ComparisonDialog::setInputs(const QString &Primary,
                                 const QString &Secondary,
                                 const QWidget *DropTarget) {
  // A single file aimed at a particular field replaces that field, even
  // when the other input is still blank. Elsewhere fill in reading order.
  const auto over = [this, DropTarget](QLineEdit *Field) {
    auto *Target = embedded() ? Field->parentWidget() : Field;
    return DropTarget &&
           (DropTarget == Target || Target->isAncestorOf(DropTarget));
  };
  if (Primary.isEmpty() &&
      (over(Paths[0]) || (!over(Paths[1]) && Paths[0]->text().isEmpty()))) {
    stageInputs(Secondary, {});
    return;
  }
  stageInputs(Primary, Secondary);
}

bool ComparisonDialog::stageInputs(const QString &Primary,
                                   const QString &Secondary) {
  if ((Primary.isEmpty() && Secondary.isEmpty()) || !acceptsSelection())
    return false;
  disconnect(StartAfterHello);
  if (Pages)
    Pages->back(true);
  if (InputsToggle)
    InputsToggle->setChecked(true);
  if (!Primary.isEmpty())
    Paths[0]->setText(Primary);
  if (!Secondary.isEmpty())
    Paths[1]->setText(Secondary);
  if (!Primary.isEmpty() && !Secondary.isEmpty() &&
      !RestorePath->text().isEmpty()) {
    RestorePath->clear();
    update();
  }
  auto *Next = Paths[Paths[0]->text().isEmpty() ? 0 : 1];
  if (embedded())
    setFocusProxy(Next);
  if (isVisible())
    Next->setFocus(Qt::OtherFocusReason);
  return true;
}

void ComparisonDialog::compareProduced(const QString &Original,
                                       const QString &Output) {
  if (Original.isEmpty() || Output.isEmpty() || Original == Output ||
      !stageInputs(Original, Output))
    return;
  // This command always opens the two files as-is, without raw overrides
  // left behind by an earlier comparison.
  for (auto *Loader : Loaders)
    Loader->setCurrentIndex(0);
  if (Session.ready()) {
    run();
    return;
  }
  // The worker's first state change reports its hello or a startup error.
  // Any intervening edit or new selection cancels this one-shot command.
  StartAfterHello = connect(
      &Session, &ComparisonSession::changed, this,
      [this] {
        if (Session.ready() && acceptsSelection())
          run();
      },
      Qt::SingleShotConnection);
}

void ComparisonDialog::openComparison(const QString &Path) {
  if (Path.isEmpty() || !acceptsSelection())
    return;
  disconnect(StartAfterHello);
  if (Pages)
    Pages->back(true);
  if (InputsToggle)
    InputsToggle->setChecked(true);
  RestorePath->setText(Path);
  RestorePath->setToolTip(Qt::convertFromPlainText(leftToRight(Path)));
  update();
}

bool ComparisonDialog::requestWorkbenchClose(QWidget *Owner) const {
  // A draft is deliberately not part of an exported comparison. It
  // survives changing inputs, but not destroying the workbench.
  return (!Session.hasUnsavedEdits() &&
          (!ReviewView || !ReviewView->hasDraftNote())) ||
         confirmDiscardEdits(Owner);
}

bool ComparisonDialog::confirmDiscardEdits(QWidget *Owner) const {
  return QMessageBox::question(
             Owner, tr("Binary comparison"),
             tr("Discard unsaved changes to this comparison?"),
             QMessageBox::Discard | QMessageBox::Cancel,
             QMessageBox::Cancel) == QMessageBox::Discard;
}

void ComparisonDialog::run(const QString &Restore) {
  if (embedded() && Session.hasUnsavedEdits() && !confirmDiscardEdits(this))
    return;
  Started = inputs();
  Starting = true;
  Began = false;
  QJsonObject Inputs[2];
  for (int I = 0; I < 2; ++I) {
    Inputs[I]["path"] = Paths[I]->text();
    if (Loaders[I]->currentIndex())
      Inputs[I]["load_options"] =
          QJsonObject{{"loader", "binary"},
                      {"processor", Loaders[I]->currentData().toString()},
                      {"base", Bases[I]->text()}};
  }
  Status->setText(tr("Loading comparison inputs…"));
  Restoring = Restore;
  // Saved reports may carry caller-selected search thresholds and allowances.
  // Keep those when rerunning; these controls own only enabled and calls.
  auto NativeRegions =
      Session.summary()["settings"].toObject()["regions"].toObject();
  NativeRegions["enabled"] = AnalyzeRegions->isChecked();
  if (RegionCalls->isChecked())
    NativeRegions["calls"] = true;
  else
    NativeRegions.remove("calls");
  Session.start(
      Inputs[0], Inputs[1],
      {{"use_names", Names->isChecked()},
       {"regions", NativeRegions},
       {"flow_regions",
        QJsonObject{{"enabled", AnalyzeFlowRegions->isChecked()},
                    {"fragments", FlowFragments->isChecked()}}},
       {"dataflow",
        QJsonObject{{"enabled", AnalyzeDataFlow->isChecked()},
                    {"profile", FlowProfile->currentData().toString()},
                    {"max_functions", FlowFunctions->value()}}},
       {"min_similarity", Threshold->value()},
       {"timeout_ms", Timeout->value() * 1000}},
      Restore);
}
void ComparisonDialog::updateVersionLink() {
  if (!AddToVersions)
    return;
  // Only hand off a saved report for this exact result. Never turn
  // pending inputs, a draft or an older mapping into new graph evidence.
  const bool Current = !SavedPath.isEmpty() && !SavedRevision.isEmpty() &&
                       SavedRevision == Session.revision() &&
                       !Session.hasUnsavedEdits() &&
                       !Session.summary()["stale"].toBool() &&
                       RestorePath->text().isEmpty() && inputs() == Compared;
  AddToVersions->setVisible(Current);
  AddToVersions->setEnabled(Session.ready() && !Session.busy());
  if (Current)
    AddToVersions->setToolTip(Qt::convertFromPlainText(SavedPath));
}

void ComparisonDialog::update() {
  const bool Idle = Session.ready() && !Session.busy();
  const bool Shown = !Session.revision().isEmpty();
  Setup->setVisible(!Shown);
  Summary->setVisible(Shown);
  if (Pages)
    FunctionTitle->setVisible(Shown);
  if (Results->isHidden() == Shown) {
    Results->setVisible(Shown);
    for (const int Edge : {0, 2}) {
      Frame->setColumnStretch(Edge, Shown || embedded() ? 0 : 1);
      Frame->setRowStretch(Edge, Shown ? 0 : 1);
    }
  }
  Cancel->setVisible(Session.cancellable() || Session.cancelRequested());
  Cancel->setEnabled(Session.cancellable() && !Session.cancelRequested());
  for (auto *Command : {Save, Regions, DataFlow}) {
    Command->setVisible(Shown && (!embedded() || Command == Save));
    Command->setEnabled(Idle && Shown);
  }
  const auto &S = Session.summary();
  if (!Restoring.isEmpty() && Idle && Session.operationMessage().isEmpty() &&
      S["restore_completed"].toBool()) {
    SavedPath = Restoring;
    SavedRevision = Session.revision();
    RestorePath->clear();
    const auto Settings = S["settings"].toObject();
    Names->setChecked(Settings["use_names"].toBool());
    AnalyzeRegions->setChecked(
        Settings["regions"].toObject()["enabled"].toBool());
    RegionCalls->setChecked(AnalyzeRegions->isChecked() &&
                            Settings["regions"].toObject()["calls"].toBool());
    const auto Flow = Settings["dataflow"].toObject();
    AnalyzeDataFlow->setChecked(Flow["enabled"].toBool());
    FlowProfile->setCurrentIndex(FlowProfile->findData(
        Flow["profile"].toString(::neverd::limits::diff::kMedSSAProfile)));
    AnalyzeFlowRegions->setChecked(
        Settings["flow_regions"].toObject()["enabled"].toBool());
    FlowFragments->setChecked(
        AnalyzeFlowRegions->isChecked() &&
        Settings["flow_regions"].toObject()["fragments"].toBool());
    FlowFunctions->setValue(Flow["max_functions"].toInt(
        ::neverd::limits::diff::kDefaultFlowFunctions));
    Threshold->setValue(Settings["min_similarity"].toDouble());
  }
  if (Idle)
    Restoring.clear();
  const bool Staged = !RestorePath->text().isEmpty();
  RestorePath->setVisible(Staged);
  ClearRestore->setVisible(Staged && !Session.busy());
  const bool Ready =
      Idle && !Paths[0]->text().isEmpty() && !Paths[1]->text().isEmpty();
  Start->setVisible(!Staged);
  Start->setEnabled(Ready && !Staged);
  Reopen->setEnabled(Ready && (!Staged || !Session.cancellable()));
  if (Reopen->property("mainAction").toBool() != Staged) {
    Reopen->setFlat(!Staged);
    Reopen->setIcon(Staged ? QIcon() : toolIcon("open"));
    Reopen->setText(Staged ? tr("Reopen comparison") : tr("Reopen…"));
    showAsMainAction(*Start, !Staged);
    showAsMainAction(*Reopen, Staged);
  }
  // A start that brought a comparison names what is shown from now on.  One
  // that failed or was cancelled left its message and the earlier comparison,
  // or none, and Return in an input may try again.
  if (Starting && Session.busy()) {
    Began = true;
  } else if (Starting) {
    if (Began && Session.operationMessage().isEmpty() &&
        !Session.revision().isEmpty()) {
      Compared = Started;
      if (InputsToggle && !Staged && Compared == inputs())
        InputsToggle->setChecked(false);
    }
    Starting = Began = false;
  }
  if (InputsToggle) {
    InputsToggle->setVisible(Shown && !Staged);
    updateVersionLink();
    SwapInputs->setVisible(InputsToggle->isChecked() && !Staged);
    SwapInputs->setEnabled(
        Idle && (!Paths[0]->text().isEmpty() || !Paths[1]->text().isEmpty()));
    RetryDetail->setVisible(DetailStopped);
  }
  // With a comparison to review, Return in its filter or tables must not
  // start another.
  if (!embedded())
    Start->setDefault(!Shown && !Staged);
  PairCommands->setVisible(Shown);
  const bool Editable = Idle && !S["stale"].toBool();
  RetryDetail->setEnabled(Editable && DetailStopped && !Session.cancellable());
  Undo->setEnabled(Editable && S["can_undo"].toBool());
  Redo->setEnabled(Editable && S["can_redo"].toBool());
  const bool Pair = !PrimaryAddress.isEmpty() && !SecondaryAddress.isEmpty();
  for (auto *B : {Confirm, Unmatch, Counterpart})
    B->setEnabled(Editable && Pair);
  Changes->setEnabled(Editable && Pair && !Session.cancellable());
  Validate->setEnabled(Editable && Pair && !Session.cancellable());
  Reviews->setEnabled(Editable && Shown && !Session.cancellable());
  Remap->setEnabled(Editable &&
                    (!PrimaryAddress.isEmpty() || !SecondaryAddress.isEmpty()));
  Impact->setEnabled(
      Editable && !Session.cancellable() &&
      !(SelectedSide == "primary" ? PrimaryAddress : SecondaryAddress)
           .isEmpty());
  Progress->setVisible(Session.busy());
  if (Session.cancelRequested() && Session.busy())
    Status->setText(
        tr("Cancellation requested — waiting for computation to stop…"));
  else if (!Session.busy() && !S.isEmpty()) {
    const auto Counts = S["counts"].toObject();
    const auto Coverage = S["coverage"].toObject();
    const auto A = Coverage["primary"].toObject(),
               B = Coverage["secondary"].toObject();
    const bool PendingInputs = !Compared.isEmpty() && inputs() != Compared;
    Summary->setText(
        Staged ? Reopen->toolTip()
        : PendingInputs
            ? tr("Showing the previous comparison. Choose Compare to use the "
                 "new inputs.")
            : tr("%1 matched  ·  %2 changed  ·  %3 ambiguous  ·  %4 / "
                 "%5 unmatched  ·  %6 / %7 incomplete  ·  %8 uncertain")
                  .arg(Counts["matches"].toInt())
                  .arg(Counts["changed"].toInt())
                  .arg(A["ambiguous"].toInt() + B["ambiguous"].toInt())
                  .arg(A["unmatched"].toInt())
                  .arg(B["unmatched"].toInt())
                  .arg(A["incomplete"].toInt())
                  .arg(B["incomplete"].toInt())
                  .arg(Counts["uncertain_without_observed_change"].toInt()));
    // A short summary needs no more than one line of its actual text.
    // Leave the remaining space for longer function names on either side.
    if (Pages)
      Summary->setMaximumWidth(Summary->fontMetrics()
                                   .size(Qt::TextSingleLine, Summary->text())
                                   .width());
    QString Text;
    if (S["stale"].toBool())
      Text = tr("Inputs changed. Reload before continuing review.");
    else if (DetailStopped)
      Text = tr("Function difference stopped. Use Retry difference to "
                "recompute; no completed instruction comparison is shown.");
    else if (S["state"] != QJsonValue("complete"))
      Text = tr("Computation stopped: %1. Partial results retained.")
                 .arg(S["state"].toString());
    else if (!PendingInputs && S["same_snapshot"].toBool() &&
             Counts["changed"].toInt() == 0)
      Text = tr("The binaries are identical (matching SHA-256). Confidence "
                "and coverage describe the analysis, not file differences.");
    else
      Text = tr("Comparison complete. Scores are heuristic; inspect coverage "
                "and evidence.");
    if (!A["discovery_complete"].toBool() || !B["discovery_complete"].toBool())
      Text += tr(" Function discovery is partial.");
    Status->setText(Text);
  } else if (Idle) {
    const auto PrimaryMissing = Paths[0]->text().isEmpty();
    Status->setText(
        PrimaryMissing || Paths[1]->text().isEmpty()
            ? tr("Select %1 input")
                  .arg(PrimaryMissing ? tr("Primary") : tr("Secondary"))
            : tr("Ready to compare two native binaries."));
  }
  if (Idle && Staged && !Shown)
    Status->setText(Reopen->toolTip());
  if (Idle && !Session.operationMessage().isEmpty())
    Status->setText(Session.operationMessage());
}
void ComparisonDialog::inventory() {
  Functions->setQuery({{"side", Side->currentData().toString()},
                       {"kind", Kind->currentData().toString()},
                       {"search", Search->text()}});
}
void ComparisonDialog::selectInventoryRow() {
  const auto Index = FunctionTable->currentIndex();
  const auto Row = Functions->row(Index.row());
  PendingFunction =
      embedded() && Index.isValid() && (Row.isEmpty() || Session.busy());
  if (!PendingFunction && !Row.isEmpty())
    selectFunction(Side->currentData().toString(), Row["address"].toString());
}
void ComparisonDialog::setFunctionTitle(const QString &Title) {
  if (embedded())
    static_cast<ElidedLabel *>(FunctionTitle)->setFullText(Title);
  else
    FunctionTitle->setText(Title);
}
void ComparisonDialog::showReview(QDialog *View) {
  if (Pages) {
    Pages->open(View);
    return;
  }
  View->show();
  View->raise();
  View->activateWindow();
}
void ComparisonDialog::showImpact(const QString &Side, const QString &Address) {
  if (!ImpactView) {
    ImpactView = new ComparisonImpactDialog(Session, this);
    connect(ImpactView, &ComparisonImpactDialog::inspectFunction, this,
            &ComparisonDialog::inspectFunction);
  }
  showReview(ImpactView);
  ImpactView->trace(Side, Address);
}
void ComparisonDialog::clearPair() {
  DetailStopped = false;
  PrimaryAddress.clear();
  SecondaryAddress.clear();
  Evidence->clear();
  PrimaryGraph->showFunction({});
  SecondaryGraph->showFunction({});
}
bool ComparisonDialog::selectFunction(QString Which, QString Address) {
  if (Address.isEmpty() || Session.busy())
    return false;
  SelectedSide = Which;
  const bool Refresh = DetailStopped;
  clearPair();
  Source->setFunctions({}, {});
  setFunctionTitle(tr("Loading %1…").arg(Address));
  Instructions->setQuery(
      {{"side", Which}, {"address", Address}, {"refresh", Refresh}});
  update();
  return true;
}
void ComparisonDialog::inspectFunction(const QString &Side,
                                       const QString &Address) {
  if (!selectFunction(Side, Address))
    return;
  if (Pages) {
    Pages->back(true);
    setFocusProxy(FunctionTable);
    emit revealRequested();
    FunctionTable->setFocus(Qt::OtherFocusReason);
  } else {
    raise();
    activateWindow();
  }
}
void ComparisonDialog::showPage(const QJsonObject &Page) {
  const auto A = Page["primary"].toObject(), B = Page["secondary"].toObject();
  const bool Stopped = !Page["computation_complete"].toBool(true);
  if (PrimaryAddress != A["address"].toString() ||
      SecondaryAddress != B["address"].toString() || DetailStopped || Stopped) {
    PrimaryAddress = A["address"].toString();
    SecondaryAddress = B["address"].toString();
    PrimaryGraph->showFunction(Stopped ? QString() : PrimaryAddress);
    SecondaryGraph->showFunction(Stopped ? QString() : SecondaryAddress);
  }
  DetailStopped = Stopped;
  auto Title = tr("%1 %2  ↔  %3 %4")
                   .arg(A["name"].toString(), PrimaryAddress,
                        B["name"].toString(), SecondaryAddress);
  if (Stopped)
    Title +=
        tr(" (difference %1)").arg(Page["state"].toString().replace('_', ' '));
  setFunctionTitle(Title);
  const auto E = Page["evidence"].toObject();
  auto ChangeText = changeList(E["changes"].toArray());
  if (ChangeText.isEmpty())
    ChangeText =
        !Stopped && E["measured"].toBool() && !E["identity_only"].toBool()
            ? tr("none observed")
            : tr("not applicable");
  QString Text =
      E.isEmpty()
          ? tr("No accepted counterpart. Inspect ambiguity candidates or "
               "choose a pair manually.")
          : tr("Match: %1\n%2\n\nSimilarity: %3\nHeuristic confidence: "
               "%4%\nChanges: %5\nAnalyst confirmed: %6\nCoverage: %7")
                .arg(E["step"].toString(), ComparisonModel::matchExplanation(E),
                     E["identity_only"].toBool()
                         ? tr("not applicable")
                         : QString::number(E["similarity"].toDouble() * 100,
                                           'f', 1) +
                               "%",
                     QString::number(E["confidence"].toDouble() * 100, 'f', 1),
                     ChangeText, E["confirmed"].toBool() ? tr("yes") : tr("no"),
                     E["identity_only"].toBool()
                         ? tr("identity only; no bodies available")
                     : E["analysis_complete"].toBool()
                         ? tr("decoded bodies complete")
                         : tr("incomplete"));
  if (!E.isEmpty() && E["measured"].toBool() && !E["identity_only"].toBool() &&
      !E["reference_comparison_complete"].toBool())
    Text += tr("\nReference identities: unresolved. Some call or data targets "
               "cannot be compared. This alone does not establish a change.");
  const auto PrimaryNames = ComparisonModel::functionNamesText(A);
  const auto SecondaryNames = ComparisonModel::functionNamesText(B);
  if (PrimaryNames != A["name"].toString() ||
      SecondaryNames != B["name"].toString())
    Text += tr("\n\nPrimary name: %1\nSecondary name: %2")
                .arg(PrimaryNames, SecondaryNames);
  Text += tr("\n\nPrimary identity: %1\nSecondary identity: %2\n\nStructural "
             "correspondence does not establish semantic equivalence or patch "
             "presence.")
              .arg(A["identity"].toString(), B["identity"].toString());
  if (Stopped)
    Text.prepend(
        tr("Function difference %1. No completed instruction comparison is "
           "available. Use Retry difference to recompute.\n\n")
            .arg(Page["state"].toString().replace('_', ' ')));
  Evidence->setPlainText(Text);
  Source->setFunctions(A, B);
  update();
}
void ComparisonDialog::edit(const QString &Kind) {
  auto A = PrimaryAddress, B = SecondaryAddress;
  if (Kind == "match") {
    const bool NeedPrimary = SelectedSide == "secondary";
    auto *Picker = new ComparisonCounterpartDialog(
        Session, SelectedSide, NeedPrimary ? B : A, NeedPrimary ? A : B, this);
    // The candidates refer to one specific selection and revision.
    // Unlike the review history, rebuild this page on the next visit.
    if (Pages)
      Pages->open(Picker, /*DiscardOnBack=*/true);
    else
      showModelessDialog(Picker, this);
    return;
  }
  Session.command("comparison_override",
                  {{"kind", Kind}, {"primary", A}, {"secondary", B}});
}
void ComparisonDialog::closeEvent(QCloseEvent *Event) {
  if (!embedded())
    QSettings().setValue("comparison/geometry", saveGeometry());
  WorkbenchTool::closeEvent(Event);
}
QStringList ComparisonDialog::inputs() const {
  QStringList Named;
  for (int I = 0; I < 2; ++I)
    Named << Paths[I]->text() << Loaders[I]->currentData().toString()
          << Bases[I]->text();
  return Named;
}
bool ComparisonDialog::event(QEvent *Event) {
  // Claim these shortcuts only on delivery from this page, never from the
  // native listing or a separate window. Draft editors keep their own Undo.
  if (embedded() && (Event->type() == QEvent::ShortcutOverride ||
                     Event->type() == QEvent::KeyPress)) {
    auto *Key = static_cast<QKeyEvent *>(Event);
    auto *Page = Pages->current();
    const bool Back = Page && (Key->matches(QKeySequence::Back) ||
                               Key->matches(QKeySequence::Cancel));
    const bool Find = Key->matches(QKeySequence::Find);
    auto *Command = Key->matches(QKeySequence::Save)   ? Save
                    : Key->matches(QKeySequence::Undo) ? Undo
                    : Key->matches(QKeySequence::Redo) ? Redo
                                                       : nullptr;
    if (Back || Find || Command) {
      Key->accept();
      if (Event->type() == QEvent::KeyPress && !Key->isAutoRepeat()) {
        if (Back)
          Pages->back();
        else if (Find) {
          auto *Filter =
              Page ? Page->findChild<QLineEdit *>(
                         qobject_cast<ComparisonCounterpartDialog *>(Page)
                             ? "counterpartSearch"
                             : "reviewCaseFilter")
                   : Search;
          if (Filter && Filter->isVisible() && Filter->isEnabled()) {
            Filter->setFocus(Qt::ShortcutFocusReason);
            Filter->selectAll();
          }
        } else if (Command->isVisible() ||
                   (Command == Save && Page && !Session.cancellable()))
          Command->click();
      }
      return true;
    }
  }
  return WorkbenchTool::event(Event);
}
void ComparisonDialog::keyPressEvent(QKeyEvent *Event) {
  const bool Return =
      (Event->key() == Qt::Key_Return || Event->key() == Qt::Key_Enter) &&
      (Event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier;
  if (!Return) {
    WorkbenchTool::keyPressEvent(Event);
    return;
  }
  // This window answers Return itself.  QDialog presses the first default
  // button among all its descendants: once a comparison exists none is left
  // here, and the key would press one in a review window that is open.  Nor
  // does a button here take the default as focus reaches it, so Return on
  // Browse would start a comparison.
  QWidget *Focus = focusWidget();
  const auto Holds = [Focus](const auto &Controls) {
    return std::find(std::begin(Controls), std::end(Controls), Focus) !=
           std::end(Controls);
  };
  if (qobject_cast<QPushButton *>(Focus) ||
      qobject_cast<QToolButton *>(Focus)) {
    // The button that holds focus.
    static_cast<QAbstractButton *>(Focus)->click();
  } else if (Holds(Paths) || Holds(Bases) || Holds(Loaders)) {
    // An input: the comparison of what the inputs now name.  Where that is
    // the one shown, the key must not throw its review away.
    if (inputs() != Compared)
      Start->click();
  } else if (Start->isDefault()) {
    // Elsewhere the default, which is Compare until a comparison exists.
    Start->click();
  }
}
} // namespace neverd::gui
