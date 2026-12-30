//===- PackageReviewDialog.cpp - Local evidence and review controls ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Present explicit capture and evidence selections, immutable classifications
/// and caller assertions without executing targets or disclosing source.
///
//===----------------------------------------------------------------------===//

#include "PackageReviewDialog.h"

#include "../Config.h"
#include "DialogReturnKey.h"
#include "ElidedLabel.h"
#include "EmptyState.h"
#include "FlowLayout.h"
#include "IconLabel.h"
#include "Icons.h"
#include "ReportTable.h"
#include "WorkbenchStyle.h"

#include <QBoxLayout>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <utility>

namespace neverd::gui::web {
namespace {
// A suggestion for the controls, never evidence that a package is valid.
// Do not open the file or inspect its contents during a drag.
QString packageFormat(const QString &FileName) {
  const auto Name = FileName.toLower();
  if (Name == "package.json")
    return QStringLiteral("package-json");
  if (Name == "package-lock.json" || Name == "npm-shrinkwrap.json")
    return QStringLiteral("npm-lock");
  if (Name.endsWith(".tar.gz") || Name.endsWith(".tgz"))
    return QStringLiteral("tgz");
  if (Name.endsWith(".tar"))
    return QStringLiteral("tar");
  if (Name.endsWith(".zip"))
    return QStringLiteral("zip");
  return {};
}

// Leave the evidence model, sort order and JSON untouched. Readers can
// search the words on screen or paste the original token from a report.
QString findingLabel(const QString &Value) {
  static constexpr struct {
    const char *Token;
    const char *Label;
  } Names[] = {
      {"coverage",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog", "Coverage")},
      {"inventory",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog", "Inventory")},
      {"integrity",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog", "Integrity")},
      {"advisory",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog", "Advisory")},
      {"attestation", QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                                        "Attestation")},
      {"behavior",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog", "Behavior")},
      {"installation",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Installation")},
      {"comparison", QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                                       "Comparison")},
      {"not_selected",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Not selected")},
      {"selected_partial_evidence",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Partial evidence")},
      {"identity_declared",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Identity declared")},
      {"identity_conflicted",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Conflicting identity")},
      {"identity_incomplete",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Incomplete identity")},
      {"retained_inventory_instance",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Inventory entry")},
      {"original_integrity",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Original file integrity")},
      {"advisory_matching",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Advisory matching")},
      {"advisory_imports_unmatched",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Unmatched advisories")},
      {"attestation_metadata",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Attestation metadata")},
      {"attestation_original_digest",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Original digest in attestation")},
      {"source_behavior",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Source behavior")},
      {"installation_traces",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Installation traces")},
      {"inventory_comparison",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Inventory comparison")},
      {"selected_behavior_comparison",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Behavior comparison")},
      {"selection_only",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Selection only")},
      {"declaration_only",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Declaration only")},
      {"unreviewed", QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                                       "Unreviewed")},
      {"needs_review",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Needs review")},
      {"accepted_risk",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Accepted risk (analyst assertion)")},
      {"false_positive",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "False positive (analyst assertion)")},
      {"not_reviewed",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Not reviewed")},
      {"caller_assertion",
       QT_TRANSLATE_NOOP("neverd::gui::web::PackageReviewDialog",
                         "Analyst assertion")},
  };
  for (const auto &Name : Names)
    if (Value == QLatin1StringView(Name.Token))
      return PackageReviewDialog::tr(Name.Label);
  return Value;
}

class FindingFilter final : public QSortFilterProxyModel {
public:
  using QSortFilterProxyModel::QSortFilterProxyModel;

  // Keep the complete column name in the reader, tooltip and accessible
  // label. The list sits beside that reader, often in half a window.
  QVariant headerData(int Section, Qt::Orientation Orientation,
                      int Role) const override {
    if (Orientation == Qt::Horizontal && Section == 4) {
      if (Role == Qt::DisplayRole)
        return PackageReviewDialog::tr("Disposition");
      if (Role == Qt::ToolTipRole || Role == Qt::AccessibleTextRole)
        Role = Qt::DisplayRole;
    }
    return QSortFilterProxyModel::headerData(Section, Orientation, Role);
  }

  QVariant data(const QModelIndex &Index, int Role) const override {
    if (Role == Qt::DecorationRole && Index.column() == 0) {
      const auto Kind = QSortFilterProxyModel::data(Index, Qt::DisplayRole);
      if (Kind == "coverage")
        return rowIcon("graph_overview");
      if (Kind == "integrity")
        return rowIcon("signatures");
      return rowIcon("package");
    }
    const auto Value = QSortFilterProxyModel::data(Index, Role);
    if (Role == Qt::DisplayRole && Index.column() != 6)
      return findingLabel(Value.toString());
    return Value;
  }

protected:
  bool filterAcceptsRow(int Row, const QModelIndex &Parent) const override {
    if (QSortFilterProxyModel::filterAcceptsRow(Row, Parent))
      return true;
    const auto Filter = filterRegularExpression();
    for (int Column = 0; Column < sourceModel()->columnCount(Parent) - 1;
         ++Column)
      if (findingLabel(
              sourceModel()->index(Row, Column, Parent).data().toString())
              .contains(Filter))
        return true;
    return false;
  }
};

// The scroll area measures the wrapped form plus the preferred height
// of the results. Reserve one table, not a full table plus a full editor.
// Ignoring the height altogether would clip the last row when text wraps.
class FindingPanes final : public QSplitter {
public:
  FindingPanes(QWidget *Parent, bool Adaptive)
      : QSplitter(Qt::Vertical, Parent), Adaptive(Adaptive) {
    if (Adaptive)
      setChildrenCollapsible(false);
  }

  QSize sizeHint() const override {
    return {QSplitter::sizeHint().width(), minimumHeight()};
  }

protected:
  void resizeEvent(QResizeEvent *Event) override {
    if (Adaptive) {
      // Allow the list and the reader roughly two short text columns
      // each. Don't reset a user's divider when resizing within one mode.
      const auto Direction =
          Event->size().width() >= 64 * fontMetrics().horizontalAdvance('M')
              ? Qt::Horizontal
              : Qt::Vertical;
      if (orientation() != Direction)
        setOrientation(Direction);
    }
    QSplitter::resizeEvent(Event);
  }

private:
  const bool Adaptive;
};

QString selection(const QComboBox *Combo) {
  return Combo->currentData().toString();
}
void fill(QComboBox *Combo, const QJsonArray &Rows, bool Optional) {
  Combo->clear();
  if (Optional)
    Combo->addItem(QCoreApplication::translate(
                       "neverd::gui::web::PackageReviewDialog", "Not selected"),
                   QString());
  for (qsizetype I = 0; I < Rows.size(); ++I) {
    const auto Row = Rows[I].toObject();
    const auto ID = Row.contains("member_id") ? Row["member_id"].toString()
                                              : Row["artifact_id"].toString();
    if (ID.isEmpty() || Row["kind"] == QJsonValue("directory") ||
        Row["availability"] == QJsonValue("metadata_only"))
      continue;
    const auto Kind = Row["kind"].toString();
    const auto Label =
        Kind == "opaque" ? PackageReviewDialog::tr("Captured file")
        : Kind == "file" ? PackageReviewDialog::tr("Archive member")
                         : Kind;
    Combo->addItem(
        QStringLiteral("%1 · %2 · %3").arg(I).arg(Label, ID.left(16)), ID);
    Combo->setItemData(Combo->count() - 1, ID, Qt::ToolTipRole);
  }
}
} // namespace

bool PackageReviewDialog::recognizes(const QString &FileName) {
  return !packageFormat(FileName).isEmpty();
}

PackageReviewDialog::PackageReviewDialog(const QString &WorkerPath,
                                         QWidget *Parent,
                                         ToolPlacement placement)
    : WorkbenchTool(Parent, placement), WorkerProgram(WorkerPath),
      Session(std::in_place, WorkerProgram, this), Model(this) {
  setObjectName(QStringLiteral("offlinePackageReview"));
  setWindowTitle(tr("Offline package review"));
  setWindowIcon(icon(QStringLiteral("package")));
  auto *Layout = new QVBoxLayout(this);
  if (embedded()) {
    Layout->setContentsMargins(
        ::neverd::limits::gui_config::kChooserViewCommandRowMargins);
  } else {
    resize(1100, 780);
    setMinimumSize(640, 480);
  }
  // At the minimum height, expanding the registry used to squeeze even
  // the container picker down to a line. Let the form and results scroll
  // together; journal actions, Stop and diagnostics stay in reach.
  Scroll = new QScrollArea(this);
  Scroll->setFrameShape(QFrame::NoFrame);
  if (embedded()) {
    // The host already resizes this page. Only the form and findings
    // should scroll; don't reserve the scroll area's preferred page size.
    Scroll->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    setFocusProxy(Scroll);
  }
  Scroll->setWidgetResizable(true);
  auto *Page = new QWidget;
  auto *Content = new QVBoxLayout(Page);
  Content->setContentsMargins(0, 0, 0, 0);
  Content->setSpacing(Layout->spacing());
  Content->setSizeConstraint(QLayout::SetMinimumSize);
  Scroll->setWidget(Page);
  Layout->addWidget(Scroll, 1);

  auto *Capture = new FlowLayout;
  CaptureFile = new QPushButton(tr("Preview file…"), Page);
  CaptureFile->setObjectName(QStringLiteral("packagePreview"));
  CaptureDirectory = new QPushButton(tr("Preview directory…"), Page);
  Commit = new QPushButton(tr("Capture preview"), Page);
  Commit->setObjectName(QStringLiteral("packageCommit"));
  Analyze = new QPushButton(tr("Assess selected evidence"), Page);
  Analyze->setObjectName(QStringLiteral("packageAssess"));
  showAsMainAction(*CaptureFile);
  styleCommandButton(*CaptureDirectory, "folder");
  styleCommandButton(*Commit, "pin");
  styleCommandButton(*Analyze, "extensions_tasks");
  Capture->addWidget(CaptureFile);
  Capture->addWidget(CaptureDirectory);
  if (!embedded())
    Capture->addWidget(Commit);
  Capture->addWidget(Analyze);
  if (embedded()) {
    InputsToggle = new QToolButton(Page);
    InputsToggle->setObjectName("packageInputs");
    InputsToggle->setProperty("glyphToggle", true);
    InputsToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    InputsToggle->setText(tr("Inputs"));
    InputsToggle->setCheckable(true);
    Capture->addWidget(InputsToggle);
    Capture->setAlignment(InputsToggle, Qt::AlignTrailing);
    connect(InputsToggle, &QToolButton::toggled, this,
            &PackageReviewDialog::showInputs);
  }
  Content->addLayout(Capture);
  Coverage =
      new QLabel(tr("Evidence coverage is partial. Analyst dispositions are "
                    "caller assertions; package safety, publisher "
                    "authentication and runtime behavior are not verified."),
                 Page);
  Coverage->setWordWrap(true);
  Coverage->setProperty("statusLine", true);
  Coverage->setTextFormat(Qt::PlainText);
  Coverage->setTextInteractionFlags(Qt::TextSelectableByKeyboard |
                                    Qt::TextSelectableByMouse);
  Content->addWidget(Coverage);
  // Before the first capture keep the selected file, its size and the
  // action together. A new preview over a live report occupies just one
  // strip; the same button still needs an explicit click.
  PreviewBand = new QWidget(Page);
  auto *Stage = new QVBoxLayout(PreviewBand);
  Stage->setContentsMargins(0, 0, 0, 0);
  // Symmetric stretch keeps the title, counts and action together even
  // in a maximized workbench. The wrapping note is not a spacer.
  Stage->addStretch();
  IntroMark = new IconLabel(icon("package"), PreviewBand);
  IntroMark->setAlignment(Qt::AlignCenter);
  Stage->addWidget(IntroMark);
  Intro = new ElidedLabel(PreviewBand);
  Intro->setObjectName("packageIntro");
  Intro->setAlignment(Qt::AlignCenter);
  auto TitleFont = Intro->font();
  TitleFont.setWeight(QFont::DemiBold);
  Intro->setFont(TitleFont);
  Stage->addWidget(Intro);
  PreviewRow = new QBoxLayout(QBoxLayout::TopToBottom);
  PreviewNote = new QLabel(PreviewBand);
  PreviewNote->setObjectName("packagePreviewNote");
  PreviewNote->setTextFormat(Qt::PlainText);
  PreviewNote->setProperty("statusLine", true);
  PreviewNote->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  PreviewNote->setWordWrap(true);
  PreviewRow->addWidget(PreviewNote);
  if (embedded())
    PreviewRow->addWidget(Commit, 0, Qt::AlignHCenter);
  Stage->addLayout(PreviewRow);
  Stage->addStretch();
  Content->addWidget(PreviewBand);
  connect(CaptureFile, &QPushButton::clicked, this, [this] {
    capturePath(
        QFileDialog::getOpenFileName(this, tr("Select local evidence")));
  });
  connect(CaptureDirectory, &QPushButton::clicked, this, [this] {
    capturePath(QFileDialog::getExistingDirectory(
        this, tr("Select local evidence directory")));
  });
  connect(Commit, &QPushButton::clicked, this, [this] {
    if (discardUnsaved(this))
      Session->commitPreview();
  });

  Form = new QWidget(Page);
  auto *Work = new QVBoxLayout(Form);
  Work->setContentsMargins(0, 0, 0, 0);
  Work->setSpacing(Content->spacing());
  Content->addWidget(Form, 1);
  Inputs = new QWidget(Form);
  auto *InputLayout = new QVBoxLayout(Inputs);
  InputLayout->setContentsMargins(0, 0, 0, 0);
  auto *Selection = new QFormLayout;
  Selection->setRowWrapPolicy(QFormLayout::WrapLongRows);
  auto *Manifest = Selection;
  auto *Settings = InputLayout;
  if (embedded()) {
    // Keep the captured name, not a newer uncommitted preview, over
    // the assessment. A long filename must not widen the dock.
    auto *Title = new QHBoxLayout;
    Title->addWidget(new IconLabel(icon("package"), Form));
    CapturedName = new ElidedLabel(Form);
    CapturedName->setObjectName("packageCapturedName");
    Title->addWidget(CapturedName, 1);
    Work->addLayout(Title);
    InputColumns = new QBoxLayout(QBoxLayout::TopToBottom);
    InputLayout->addLayout(InputColumns);
    InputColumns->addLayout(Selection, 1);
    Settings = new QVBoxLayout;
    InputColumns->addLayout(Settings, 1);
    Manifest = new QFormLayout;
    Manifest->setRowWrapPolicy(QFormLayout::WrapLongRows);
    Settings->addLayout(Manifest);
  } else {
    InputLayout->addLayout(Selection);
  }
  Work->addWidget(Inputs);
  Artifact = new QComboBox(Form);
  Artifact->setObjectName(QStringLiteral("packageArtifact"));
  Container = new QComboBox(Form);
  Container->setObjectName(QStringLiteral("packageContainer"));
  Container->addItem(tr("Loose manifest / lock file"), QStringLiteral("root"));
  for (const auto *Format : {"tgz", "tar", "zip"})
    Container->addItem(QString::fromLatin1(Format),
                       QString::fromLatin1(Format));
  auto *ArchiveRow = new FlowLayout;
  Container->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  ArchiveRow->addWidget(Container);
  Extract = new QPushButton(tr("Inspect archive"), Form);
  Extract->setObjectName(QStringLiteral("packageExtract"));
  styleCommandButton(*Extract, "package");
  ArchiveRow->addWidget(Extract);
  Member = new QComboBox(Form);
  Member->setObjectName(QStringLiteral("packageMember"));
  Kind = new QComboBox(Form);
  Kind->setObjectName("packageManifestFormat");
  Kind->addItem(QStringLiteral("package.json"), QStringLiteral("package-json"));
  Kind->addItem(tr("npm lockfile"), QStringLiteral("npm-lock"));
  Selection->addRow(tr("Captured artifact"), Artifact);
  Selection->addRow(tr("Container"), ArchiveRow);
  Manifest->addRow(tr("Manifest member"), Member);
  Manifest->addRow(tr("Manifest format"), Kind);
  // A loose manifest has neither an archive to inspect nor a member to
  // choose. Keep the selector that brings the pair back in view.
  const auto ShowArchive = [this, Manifest] {
    const bool Archive = selection(Container) != u"root";
    Extract->setVisible(Archive);
    Manifest->setRowVisible(Member, Archive);
  };
  ShowArchive();
  connect(Container, &QComboBox::currentIndexChanged, this, ShowArchive);
  const auto ChangedArchive = [this] {
    Member->clear();
    updateState();
  };
  connect(Container, &QComboBox::currentIndexChanged, this, ChangedArchive);
  connect(Artifact, &QComboBox::currentIndexChanged, this, ChangedArchive);
  connect(Member, &QComboBox::currentIndexChanged, this,
          &PackageReviewDialog::updateState);
  connect(Extract, &QPushButton::clicked, this, [this] {
    if (discardUnsaved(this))
      Session->extractArchive(selection(Artifact), selection(Container));
  });

  Registry = new QGroupBox(tr("Include captured registry declarations"), Form);
  Registry->setObjectName(QStringLiteral("packageRegistry"));
  Registry->setCheckable(true);
  Registry->setChecked(false);
  // A rule beside the title, no frame: unchecked, the box shows no fields
  // for a frame to hold.
  Registry->setFlat(true);
  auto *RegistryOuter = new QVBoxLayout(Registry);
  RegistryOuter->setContentsMargins(0, 0, 0, 0);
  auto *RegistryFields = new QWidget(Registry);
  RegistryOuter->addWidget(RegistryFields);
  auto *RegistryLayout = new QFormLayout(RegistryFields);
  RegistryLayout->setRowWrapPolicy(QFormLayout::WrapLongRows);
  RegistryOriginal = new QComboBox(Registry);
  RegistryOriginal->setObjectName(QStringLiteral("packageRegistryOriginal"));
  RegistryMetadata = new QComboBox(Registry);
  RegistryMetadata->setObjectName(QStringLiteral("packageRegistryMetadata"));
  RegistryDescriptor = new QComboBox(Registry);
  RegistryDescriptor->setObjectName(
      QStringLiteral("packageRegistryDescriptor"));
  RegistryLayout->addRow(tr("Original bytes"), RegistryOriginal);
  RegistryLayout->addRow(tr("Registry metadata"), RegistryMetadata);
  RegistryLayout->addRow(tr("Capture descriptor"), RegistryDescriptor);
  RegistryFields->setVisible(false);
  connect(Registry, &QGroupBox::toggled, RegistryFields, &QWidget::setVisible);
  Settings->addWidget(Registry);
  connect(Analyze, &QPushButton::clicked, this, [this] {
    if (!discardUnsaved(this))
      return;
    RegistrySelection R;
    if (Registry->isChecked())
      R = {selection(RegistryOriginal), selection(RegistryMetadata),
           selection(RegistryDescriptor)};
    Session->assess(manifestID(), selection(Kind), R);
  });

  auto *Splitter = new FindingPanes(Form, embedded());
  Splitter->setObjectName("packagePanes");
  auto *List = new QWidget(Splitter);
  auto *ListLayout = new QVBoxLayout(List);
  ListLayout->setContentsMargins(0, 0, 0, 0);
  Search = makeFilterEdit(List);
  Search->setObjectName(QStringLiteral("packageFindingFilter"));
  Search->setPlaceholderText(
      tr("Filter evidence, confidence, disposition or ID"));
  Search->setAccessibleName(tr("Filter findings"));
  Search->setToolTip(
      Search->accessibleName() + " (" +
      QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText) +
      ')');
  ListLayout->addWidget(Search);
  Filter = new FindingFilter(this);
  Filter->setSourceModel(&Model);
  Filter->setFilterKeyColumn(-1);
  Filter->setFilterCaseSensitivity(Qt::CaseInsensitive);
  connect(Search, &QLineEdit::textChanged, Filter,
          &QSortFilterProxyModel::setFilterFixedString);
  if (embedded()) {
    // Coverage rows often share a kind and status. Share the available
    // width between Binding and Evidence, keeping the disposition in
    // view and respecting the reader's manual column widths.
    auto *Rows = new ReportTable(List, Filter, "packageFindings", {2, 1});
    for (int Column : {3, 5, 6})
      Rows->hideColumn(Column);
    Rows->horizontalHeader()->moveSection(2, 1);
    const int Width = Rows->fontMetrics().horizontalAdvance('M');
    Rows->horizontalHeader()->setDefaultSectionSize(7 * Width);
    Rows->setInitialWidth(0, 8 * Width);
    Rows->setInitialWidth(4, 9 * Width);
    Table = Rows;
  } else {
    Table = ReportTable::byHeadings(List, Filter, "packageFindings");
  }
  Table->setSortingEnabled(true);
  ListLayout->addWidget(Table, 1);
  Empty = emptyStateLabel(*Table, {});
  Empty->setObjectName("packageEmptyFindings");
  connect(Filter, &QAbstractItemModel::modelReset, this, [this] {
    showEmptyFindings();
    // Select by model index. In a mirrored table, selectRow(0) can miss
    // the first finding while the header is still laying out its columns.
    auto Current = Filter->index(0, 0);
    if (!RestoreFinding.isEmpty()) {
      for (int Row = 0; Row < Model.rowCount(); ++Row) {
        if (Model.finding(Row).value("finding_id").toString() ==
            RestoreFinding) {
          // A changed disposition can move the row or filter it out. In
          // the latter case don't arm Record for an unrelated finding.
          Current = Filter->mapFromSource(Model.index(Row, 0));
          break;
        }
      }
      RestoreFinding.clear();
    }
    Table->setCurrentIndex(Current);
  });
  connect(Filter, &QAbstractItemModel::rowsRemoved, this,
          &PackageReviewDialog::showEmptyFindings);
  connect(Filter, &QAbstractItemModel::rowsInserted, this,
          &PackageReviewDialog::showEmptyFindings);

  auto *ReviewArea = Work;
  Details = new QPlainTextEdit;
  Details->setObjectName(QStringLiteral("packageFindingDetails"));
  Details->setReadOnly(true);
  Details->setAccessibleName(tr("Selected finding evidence anchors"));
  if (embedded()) {
    Reading = new QWidget(Splitter);
    ReviewArea = new QVBoxLayout(Reading);
    ReviewArea->setContentsMargins(0, 0, 0, 0);
    auto *Tabs = new QTabWidget(Reading);
    Tabs->setObjectName("packageReading");
    Tabs->setDocumentMode(true);
    Summary = new QTableWidget(0, 2, Tabs);
    Summary->setObjectName("packageFindingSummary");
    Summary->setAccessibleName(Details->accessibleName());
    Summary->setEditTriggers(QAbstractItemView::NoEditTriggers);
    Summary->setSelectionMode(QAbstractItemView::SingleSelection);
    Summary->setShowGrid(false);
    Summary->setTextElideMode(Qt::ElideMiddle);
    Summary->verticalHeader()->hide();
    Summary->horizontalHeader()->hide();
    Summary->horizontalHeader()->setSectionResizeMode(
        0, QHeaderView::ResizeToContents);
    Summary->horizontalHeader()->setStretchLastSection(true);
    Tabs->addTab(Summary, icon("view_details"), tr("Details"));
    Details->setLayoutDirection(Qt::LeftToRight);
    Tabs->addTab(Details, icon("text_view"), QStringLiteral("JSON"));
    ReviewArea->addWidget(Tabs, 1);
  } else {
    Reading = Details;
    Splitter->addWidget(Reading);
  }
  Splitter->setStretchFactor(0, 3);
  Splitter->setStretchFactor(1, embedded() ? 2 : 1);
  Splitter->setMinimumHeight(Table->sizeHint().height() +
                             Search->sizeHint().height());
  if (embedded())
    Scroll->setMinimumHeight(Table->horizontalHeader()->sizeHint().height() +
                             Table->verticalHeader()->defaultSectionSize());
  Work->addWidget(Splitter, 1);
  connect(Table->selectionModel(), &QItemSelectionModel::currentChanged, this,
          [this] {
            showFinding();
            updateState();
          });

  auto *ReviewRow = new FlowLayout;
  Disposition = new QComboBox(Form);
  Disposition->setObjectName(QStringLiteral("packageDisposition"));
  Disposition->addItem(tr("Unreviewed"), QStringLiteral("unreviewed"));
  Disposition->addItem(tr("Needs review"), QStringLiteral("needs_review"));
  Disposition->addItem(tr("Accepted risk (analyst assertion)"),
                       QStringLiteral("accepted_risk"));
  Disposition->addItem(tr("False positive (analyst assertion)"),
                       QStringLiteral("false_positive"));
  Apply = new QPushButton(tr("Record disposition"), Form);
  Apply->setObjectName(QStringLiteral("packageRecord"));
  styleCommandButton(*Apply, "rename");
  ReviewRow->addWidget(Disposition);
  ReviewRow->addWidget(Apply);
  ReviewArea->addLayout(ReviewRow);
  connect(Apply, &QPushButton::clicked, this, [this] {
    // The last published head cannot tell us about this click until the
    // worker has returned the new assessment and its journal.
    PendingDisposition = true;
    Session->review(selectedFinding()["finding_id"].toString(),
                    selection(Disposition));
  });

  Save = new QPushButton(tr("Save review…"), this);
  Save->setObjectName(QStringLiteral("packageSave"));
  Save->setToolTip(
      Save->text() + " (" +
      QKeySequence(QKeySequence::Save).toString(QKeySequence::NativeText) +
      ')');
  Load = new QPushButton(tr("Load review…"), this);
  Restore = new QPushButton(tr("Restore loaded review"), this);
  Restore->setObjectName(QStringLiteral("packageRestore"));
  Cancel = new QPushButton(tr("Stop worker"), this);
  Cancel->setObjectName(QStringLiteral("packageStop"));
  styleCommandButton(*Save, "save");
  styleCommandButton(*Load, "open");
  styleCommandButton(*Restore, "undo");
  styleCommandButton(*Cancel, "cancel");
  auto *Journal = new FlowLayout;
  for (auto *Button : {Save, Load, Restore, Cancel})
    Journal->addWidget(Button);
  Journal->setAlignment(Cancel, Qt::AlignTrailing);
  Layout->addLayout(Journal);
  connect(Save, &QPushButton::clicked, this, &PackageReviewDialog::saveJournal);
  connect(Load, &QPushButton::clicked, this, &PackageReviewDialog::loadJournal);
  connect(Restore, &QPushButton::clicked, this,
          [this] { Session->restore(LoadedJournal); });
  connect(Cancel, &QPushButton::clicked, this, [this] { Session->cancel(); });
  JournalStatus = new QLabel(this);
  JournalStatus->setObjectName(QStringLiteral("packageJournalStatus"));
  JournalStatus->setWordWrap(true);
  JournalStatus->setTextFormat(Qt::PlainText);
  JournalStatus->hide();
  Layout->addWidget(JournalStatus);
  Status = new QLabel(tr("Starting NeverD analysis worker…"), this);
  Status->setWordWrap(true);
  Status->setTextFormat(Qt::PlainText);
  Status->setProperty("statusLine", true);
  Layout->addWidget(Status);
  Progress = new QProgressBar(this);
  Progress->setRange(0, 0);
  Progress->setAccessibleName(tr("Offline evidence analysis in progress"));
  Layout->addWidget(Progress);
  // Return in the filter must not open the file chooser.
  leaveWithoutDefaultButton(*this);
  connectSession();
  updateState();
}

void PackageReviewDialog::connectSession() {
  connect(&*Session, &PackageSession::changed, this,
          &PackageReviewDialog::updateState);
  connect(&*Session, &PackageSession::artifactsReady, this,
          &PackageReviewDialog::fillArtifacts);
  connect(&*Session, &PackageSession::membersReady, this,
          &PackageReviewDialog::fillMembers);
  connect(&*Session, &PackageSession::assessmentReady, this,
          &PackageReviewDialog::showAssessment);
}

bool PackageReviewDialog::canRestart() const {
  return embedded() && Session->stopped();
}

bool PackageReviewDialog::event(QEvent *Event) {
  if (Event->type() == QEvent::Resize && InputColumns) {
    const int Width = static_cast<QResizeEvent *>(Event)->size().width();
    InputColumns->setDirection(Width >=
                                       74 * fontMetrics().horizontalAdvance('M')
                                   ? QBoxLayout::LeftToRight
                                   : QBoxLayout::TopToBottom);
  }
  if (Event->type() == QEvent::LayoutDirectionChange && InputsToggle)
    showInputs();
  // Own only keys from the focused page. A second QShortcut would make
  // the workbench's shortcuts ambiguous, even when Save is unavailable.
  if (Event->type() == QEvent::ShortcutOverride ||
      Event->type() == QEvent::KeyPress) {
    const auto *Key = static_cast<QKeyEvent *>(Event);
    const bool Find = Key->matches(QKeySequence::Find);
    if (Find || Key->matches(QKeySequence::Save)) {
      Event->accept();
      if (Event->type() == QEvent::KeyPress && !Key->isAutoRepeat()) {
        if (Find && Form->isVisible()) {
          Search->setFocus(Qt::ShortcutFocusReason);
          Search->selectAll();
          Scroll->ensureWidgetVisible(Search);
        } else if (!Find) {
          Save->click();
        }
      }
      return true;
    }
  }
  return WorkbenchTool::event(Event);
}

void PackageReviewDialog::capturePath(const QString &Path) {
  if (Path.isEmpty())
    return;
  // Closing a tab retains the report. Only another explicit input may
  // restart its stopped worker; showing the page or loading a journal
  // must not rebuild the old evidence or replay any analyst decisions.
  if (canRestart()) {
    Session.emplace(WorkerProgram, this);
    connectSession();
  }
  // A drop can create the tool before its private worker has started.
  // Keep just the latest selection; capture still needs an explicit click.
  PendingCapture = Path;
  Scroll->verticalScrollBar()->setValue(0);
  updateState();
}

QString PackageReviewDialog::manifestID() const {
  return selection(Container) == u"root" ? selection(Artifact)
                                         : selection(Member);
}
QJsonObject PackageReviewDialog::selectedFinding() const {
  return Model.finding(Filter->mapToSource(Table->currentIndex()).row());
}
void PackageReviewDialog::fillArtifacts() {
  // Configure the new report only once capture succeeds. Previewing a
  // replacement must not reset the previous report's member selection.
  if (embedded()) {
    CapturedName->setFullText(PreviewName);
    Search->clear();
    const int Archive = Container->findData(PreviewFormat);
    const int Manifest = Kind->findData(PreviewFormat);
    Container->setCurrentIndex(Archive >= 0 ? Archive : 0);
    Kind->setCurrentIndex(Manifest >= 0 ? Manifest : 0);
  }
  for (auto *Combo :
       {Artifact, RegistryOriginal, RegistryMetadata, RegistryDescriptor})
    fill(Combo, Session->artifacts(), Combo != Artifact);
  Member->clear();
  clearReport();
}
void PackageReviewDialog::fillMembers() {
  fill(Member, Session->members(), false);
  clearReport();
}
void PackageReviewDialog::clearReport() {
  DisplayedJournal = {};
  Model.setRows({});
  Details->clear();
  SavedHead.clear();
  updateState();
}
void PackageReviewDialog::showAssessment() {
  if (LoadedJournal.value("package_assessment_id") ==
          Session->assessment()["package_assessment_id"] &&
      LoadedJournal.value("review_head_id") ==
          Session->assessment()["review_head_id"])
    SavedHead = LoadedJournal.value("review_head_id").toString();
  if (DisplayedJournal.value("package_assessment_id") ==
      Session->assessment().value("package_assessment_id"))
    RestoreFinding = selectedFinding().value("finding_id").toString();
  // Save and quit refer to the last complete report, not the state of
  // a stopped worker or a new, still uncommitted preview.
  DisplayedJournal = Session->journal();
  Model.setRows(Session->findings());
  showFinding();
  updateState();
}
void PackageReviewDialog::showFinding() {
  const auto Finding = selectedFinding();
  if (Summary) {
    const auto Current = Table->currentIndex();
    Summary->setRowCount(Finding.isEmpty() ? 0 : Model.columnCount());
    for (int Row = 0; Row < Summary->rowCount(); ++Row) {
      const auto Name =
          Model.headerData(Row, Qt::Horizontal, Qt::DisplayRole).toString();
      const auto Value = Current.siblingAtColumn(Row).data().toString();
      auto *Key = new QTableWidgetItem(Name);
      auto *Text = new QTableWidgetItem(Value);
      Key->setToolTip(Name);
      Text->setToolTip(
          Current.siblingAtColumn(Row).data(Qt::ToolTipRole).toString());
      Summary->setItem(Row, 0, Key);
      Summary->setItem(Row, 1, Text);
    }
  }
  if (Finding.isEmpty())
    Details->clear();
  else
    Details->setPlainText(QString::fromUtf8(
        QJsonDocument(Finding).toJson(QJsonDocument::Indented)));
}
void PackageReviewDialog::showEmptyFindings() {
  const bool NoReport = Model.rowCount() == 0;
  if (Filter->rowCount() || (NoReport && !embedded())) {
    Empty->hide();
    return;
  }
  if (!NoReport || !Session->assessment().isEmpty())
    Empty->setText(
        QCoreApplication::translate("neverd::gui::ChooserView", "No results"));
  else if (selection(Container) != u"root" && selection(Member).isEmpty())
    Empty->setText(tr("Inspect the archive, then select a manifest."));
  else
    Empty->setText(tr("Assess the selected evidence to see findings here."));
  Empty->show();
}

void PackageReviewDialog::showInputs() {
  // Only collapse the form after an assessment. It must be reachable
  // immediately on capture, even if the old assessment had it closed.
  const bool Results = Model.rowCount() > 0;
  const bool Open = !Results || InputsToggle->isChecked();
  InputsToggle->setVisible(Results);
  InputsToggle->setArrowType(Open              ? Qt::DownArrow
                             : isRightToLeft() ? Qt::LeftArrow
                                               : Qt::RightArrow);
  Inputs->setVisible(Open);
  Analyze->setVisible(!Form->isHidden() && Open);
}

QString PackageReviewDialog::previewSummary() const {
  const auto Counts = tr("Artifacts: %1 · Bytes: %2")
                          .arg(locale().toString(
                              Session->preview()["artifact_count"].toInteger()))
                          .arg(Session->preview()["input_bytes"].toString());
  const auto Notice =
      tr("Capture reads local bytes; source and names remain private.");
  return Counts +
         (Intro->isHidden() ? QStringLiteral(" · ") : QStringLiteral("\n")) +
         Notice;
}

void PackageReviewDialog::showCaptureState() {
  // Before capture there is no inventory, registry or table to search.
  // A new preview may coexist with the last completed assessment.
  const bool Captured =
      !Session->artifacts().isEmpty() || !DisplayedJournal.isEmpty();
  const bool Report = !embedded() || Captured;
  const bool Preview = !Session->preview().isEmpty() && Session->ready();
  Form->setVisible(Report);
  IntroMark->setVisible(!Report);
  Intro->setVisible(!Report);
  if (!Report)
    Intro->setFullText(Preview && !PreviewName.isEmpty()
                           ? PreviewName
                           : tr("Drop a package, manifest or folder here"));
  PreviewBand->setVisible(!Report || (Captured && Preview));
  PreviewRow->setDirection(Report ? QBoxLayout::LeftToRight
                                  : QBoxLayout::TopToBottom);
  PreviewRow->setStretch(0, Report ? 1 : 0);
  PreviewNote->setAlignment(Report ? Qt::AlignLeading | Qt::AlignVCenter
                                   : Qt::AlignCenter);
  PreviewNote->setVisible(Preview);
  if (Preview)
    PreviewNote->setText(
        Report
            ? tr("Preview: %1. The review below stays unchanged until capture.")
                  .arg(PreviewName)
            : previewSummary());
  if (!embedded())
    return;
  Commit->setVisible(Preview);
  showInputs();
  // Follow the user's next step, not the first button. Once a report is
  // visible, opening another file must not outshine the current findings.
  const auto Primary = [](QPushButton *Button, bool Active,
                          const QString &Glyph) {
    if (Button->property("mainAction").toBool() == Active)
      return;
    Button->setFlat(!Active);
    Button->setIcon(Active ? QIcon() : icon(Glyph));
    showAsMainAction(*Button, Active);
  };
  const bool Prepare = !Preview && Captured && Model.rowCount() == 0;
  Primary(CaptureFile, !Preview && !Captured, "file");
  Primary(Commit, Preview, "pin");
  Primary(Extract,
          Prepare && selection(Container) != u"root" &&
              selection(Member).isEmpty(),
          "package");
  Primary(Analyze, Prepare && !manifestID().isEmpty(), "extensions_tasks");
}

void PackageReviewDialog::updateState() {
  if (!Session->busy())
    PendingDisposition = false;
  if (!Session->busy() && !PendingCapture.isEmpty()) {
    const auto Path = std::exchange(PendingCapture, {});
    if (Session->ready()) {
      const QFileInfo Info(Path);
      PreviewName = Info.fileName();
      PreviewFormat = Info.isFile() ? packageFormat(PreviewName) : QString();
      Session->previewCapture(Path);
      return;
    }
  }
  const bool Idle = Session->ready() && !Session->busy();
  const bool HasAssessment =
      !Session->assessment().isEmpty() && !Session->findings().isEmpty();
  const bool CanPreview = Idle || canRestart();
  const bool Captured = Idle && !Session->artifacts().isEmpty();
  CaptureFile->setEnabled(CanPreview);
  CaptureDirectory->setEnabled(CanPreview);
  Commit->setEnabled(Idle && !Session->preview().isEmpty());
  showCaptureState();
  showEmptyFindings();
  Artifact->setEnabled(Captured);
  Container->setEnabled(Idle);
  Member->setEnabled(Captured && selection(Container) != u"root");
  Kind->setEnabled(Idle);
  Registry->setEnabled(Captured);
  Extract->setEnabled(Captured && !selection(Artifact).isEmpty() &&
                      selection(Container) != u"root");
  Analyze->setEnabled(Captured && !manifestID().isEmpty());
  // These belong to the report, not to a filter hit. A search with no
  // matches should not move the splitter or lose the chosen disposition.
  const bool HasRows = Model.rowCount() > 0;
  Reading->setVisible(HasRows);
  Disposition->setVisible(HasRows);
  Apply->setVisible(HasRows);
  Apply->setEnabled(Idle && HasAssessment && !selectedFinding().isEmpty());
  Save->setEnabled(!Session->busy() && HasRows && !DisplayedJournal.isEmpty());
  Load->setEnabled(!Session->busy());
  Restore->setEnabled(Idle && HasAssessment && Session->canRestore() &&
                      !LoadedJournal.isEmpty());
  Cancel->setEnabled(Session->ready() || Session->busy());
  Progress->setVisible(Session->busy());
  Status->setVisible(Intro->isHidden() || Session->preview().isEmpty() ||
                     Session->busy() || !Session->error().isEmpty());
  if (!Session->error().isEmpty())
    Status->setText(tr("Operation refused: %1").arg(Session->error()));
  else if (Session->busy())
    Status->setText(tr("Reading bounded offline evidence…"));
  else if (!Session->preview().isEmpty())
    Status->setText(previewSummary());
  else if (HasAssessment)
    Status->setText(
        tr("%1 findings · %2 analyst decisions · partial coverage · head %3")
            .arg(locale().toString(Session->findings().size()))
            .arg(locale().toString(
                Session->assessment()["decision_count"].toInteger()))
            .arg(Session->assessment()["review_head_id"].toString().left(16)));
  else if (Session->ready())
    Status->setText(tr("Select local evidence to preview or assess."));
}
void PackageReviewDialog::saveJournal() {
  const auto Path = QFileDialog::getSaveFileName(
      this, tr("Save local review"), {}, tr("NeverD review (*.ndreview)"));
  if (Path.isEmpty())
    return;
  QString Error;
  JournalStatus->show();
  if (!ReviewJournal::save(Path, DisplayedJournal, Error)) {
    JournalStatus->setText(tr("Review save refused: %1").arg(Error));
    return;
  }
  SavedHead = DisplayedJournal.value("review_head_id").toString();
  JournalStatus->setText(
      tr("Saved opaque evidence IDs and analyst assertions locally."));
}
void PackageReviewDialog::loadJournal() {
  openJournal(QFileDialog::getOpenFileName(this, tr("Load local review"), {},
                                           tr("NeverD review (*.ndreview)")));
}
void PackageReviewDialog::openJournal(const QString &Path) {
  if (Path.isEmpty())
    return;
  QString Error;
  JournalStatus->show();
  const auto Journal = ReviewJournal::load(Path, Error);
  if (!Journal) {
    LoadedJournal = {};
    JournalStatus->setText(tr("Review load refused: %1").arg(Error));
    updateState();
    return;
  }
  LoadedJournal = *Journal;
  JournalStatus->setText(
      tr("Loaded %1 assertions. Restore validates the entire chain against the "
         "current assessment; nothing has been applied.")
          .arg(locale().toString(
              LoadedJournal.value("decisions").toArray().size())));
  updateState();
}
bool PackageReviewDialog::requestWorkbenchClose(QWidget *Owner) {
  return discardUnsaved(Owner);
}
bool PackageReviewDialog::discardUnsaved(QWidget *Owner) {
  if (!PendingDisposition &&
      (DisplayedJournal.value("decisions").toArray().isEmpty() ||
       DisplayedJournal.value("review_head_id").toString() == SavedHead))
    return true;
  return QMessageBox::question(
             Owner, tr("Unsaved review"),
             tr("Discard unsaved analyst assertions and continue?"),
             QMessageBox::Discard | QMessageBox::Cancel,
             QMessageBox::Cancel) == QMessageBox::Discard;
}
void PackageReviewDialog::done(int Result) {
  if (embedded() || !discardUnsaved(this))
    return;
  Session->cancel();
  WorkbenchTool::done(Result);
}
} // namespace neverd::gui::web
