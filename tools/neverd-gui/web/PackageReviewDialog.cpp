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

#include "DialogReturnKey.h"
#include "EmptyState.h"
#include "FlowLayout.h"
#include "Icons.h"
#include "WorkbenchStyle.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QTableView>
#include <QVBoxLayout>

namespace neverd::gui::web {
namespace {
// Only the workbench knows the theme. Sorting and filtering still operate
// on the unadorned evidence text.
class FindingFilter final : public QSortFilterProxyModel {
public:
  using QSortFilterProxyModel::QSortFilterProxyModel;

  QVariant data(const QModelIndex &Index, int Role) const override {
    if (Role == Qt::DecorationRole && Index.column() == 0)
      return rowIcon(QStringLiteral("package"));
    return QSortFilterProxyModel::data(Index, Role);
  }
};

// The scroll area measures the wrapped form plus the preferred height
// of the results. Reserve one table, not a full table plus a full editor.
// Ignoring the height altogether would clip the last row when text wraps.
class FindingPanes final : public QSplitter {
public:
  using QSplitter::QSplitter;

  QSize sizeHint() const override {
    return {QSplitter::sizeHint().width(), minimumHeight()};
  }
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
    Combo->addItem(QStringLiteral("%1 · %2 · %3")
                       .arg(I)
                       .arg(Row["kind"].toString(), ID.left(16)),
                   ID);
    Combo->setItemData(Combo->count() - 1, ID, Qt::ToolTipRole);
  }
}
} // namespace

PackageReviewDialog::PackageReviewDialog(const QString &WorkerPath,
                                         QWidget *Parent)
    : QDialog(Parent), Session(WorkerPath, this), Model(this) {
  setObjectName(QStringLiteral("offlinePackageReview"));
  setWindowTitle(tr("Offline package review"));
  setWindowIcon(icon(QStringLiteral("package")));
  setWindowFlags((windowFlags() | Qt::WindowMinMaxButtonsHint) &
                 ~Qt::WindowContextHelpButtonHint);
  setAttribute(Qt::WA_DeleteOnClose);
  resize(1100, 780);
  setMinimumSize(640, 480);
  auto *Layout = new QVBoxLayout(this);
  // At the minimum height, expanding the registry used to squeeze even
  // the container picker down to a line. Let the form and results scroll
  // together; journal actions, Stop and diagnostics stay in reach.
  auto *Scroll = new QScrollArea(this);
  Scroll->setFrameShape(QFrame::NoFrame);
  Scroll->setWidgetResizable(true);
  auto *Body = new QWidget;
  auto *Work = new QVBoxLayout(Body);
  Work->setContentsMargins(0, 0, 0, 0);
  Work->setSpacing(Layout->spacing());
  Work->setSizeConstraint(QLayout::SetMinimumSize);
  Scroll->setWidget(Body);
  Layout->addWidget(Scroll, 1);

  auto *Capture = new FlowLayout;
  CaptureFile = new QPushButton(tr("Preview file…"), Body);
  CaptureDirectory = new QPushButton(tr("Preview directory…"), Body);
  Commit = new QPushButton(tr("Capture preview"), Body);
  Analyze = new QPushButton(tr("Assess selected evidence"), Body);
  Analyze->setObjectName(QStringLiteral("packageAssess"));
  showAsMainAction(*CaptureFile);
  styleCommandButton(*CaptureDirectory, "folder");
  styleCommandButton(*Commit, "pin");
  styleCommandButton(*Analyze, "extensions_tasks");
  for (auto *Button : {CaptureFile, CaptureDirectory, Commit, Analyze})
    Capture->addWidget(Button);
  Work->addLayout(Capture);
  Coverage =
      new QLabel(tr("Evidence coverage is partial. Analyst dispositions are "
                    "caller assertions; package safety, publisher "
                    "authentication and runtime behavior are not verified."),
                 Body);
  Coverage->setWordWrap(true);
  Coverage->setProperty("statusLine", true);
  Coverage->setTextFormat(Qt::PlainText);
  Coverage->setTextInteractionFlags(Qt::TextSelectableByKeyboard |
                                    Qt::TextSelectableByMouse);
  Work->addWidget(Coverage);
  connect(CaptureFile, &QPushButton::clicked, this, [this] {
    const auto Path =
        QFileDialog::getOpenFileName(this, tr("Select local evidence"));
    if (!Path.isEmpty())
      Session.previewCapture(Path);
  });
  connect(CaptureDirectory, &QPushButton::clicked, this, [this] {
    const auto Path = QFileDialog::getExistingDirectory(
        this, tr("Select local evidence directory"));
    if (!Path.isEmpty())
      Session.previewCapture(Path);
  });
  connect(Commit, &QPushButton::clicked, this, [this] {
    if (discardUnsaved())
      Session.commitPreview();
  });

  auto *Selection = new QFormLayout;
  Selection->setRowWrapPolicy(QFormLayout::WrapLongRows);
  Artifact = new QComboBox(Body);
  Artifact->setObjectName(QStringLiteral("packageArtifact"));
  Container = new QComboBox(Body);
  Container->setObjectName(QStringLiteral("packageContainer"));
  Container->addItem(tr("Loose manifest / lock file"), QStringLiteral("root"));
  for (const auto *Format : {"tgz", "tar", "zip"})
    Container->addItem(QString::fromLatin1(Format),
                       QString::fromLatin1(Format));
  auto *ArchiveRow = new QHBoxLayout;
  ArchiveRow->addWidget(Container, 1);
  Extract = new QPushButton(tr("Inspect archive"), Body);
  Extract->setObjectName(QStringLiteral("packageExtract"));
  styleCommandButton(*Extract, "package");
  ArchiveRow->addWidget(Extract);
  Member = new QComboBox(Body);
  Member->setObjectName(QStringLiteral("packageMember"));
  Kind = new QComboBox(Body);
  for (const auto *Input : {"package-json", "npm-lock"})
    Kind->addItem(QString::fromLatin1(Input), QString::fromLatin1(Input));
  Selection->addRow(tr("Captured artifact"), Artifact);
  Selection->addRow(tr("Container"), ArchiveRow);
  Selection->addRow(tr("Manifest member"), Member);
  Selection->addRow(tr("Manifest format"), Kind);
  Work->addLayout(Selection);
  // A loose manifest has neither an archive to inspect nor a member to
  // choose. Keep the selector that brings the pair back in view.
  const auto ShowArchive = [this, Selection] {
    const bool Archive = selection(Container) != u"root";
    Extract->setVisible(Archive);
    Selection->setRowVisible(Member, Archive);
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
    if (discardUnsaved())
      Session.extractArchive(selection(Artifact), selection(Container));
  });

  Registry = new QGroupBox(tr("Include captured registry declarations"), Body);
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
  Work->addWidget(Registry);
  connect(Analyze, &QPushButton::clicked, this, [this] {
    if (!discardUnsaved())
      return;
    RegistrySelection R;
    if (Registry->isChecked())
      R = {selection(RegistryOriginal), selection(RegistryMetadata),
           selection(RegistryDescriptor)};
    Session.assess(manifestID(), selection(Kind), R);
  });

  auto *Search = makeFilterEdit(Body);
  Search->setObjectName(QStringLiteral("packageFindingFilter"));
  Search->setPlaceholderText(
      tr("Filter evidence, confidence, disposition or ID"));
  Search->setAccessibleName(tr("Filter findings"));
  Work->addWidget(Search);
  Filter = new FindingFilter(this);
  Filter->setSourceModel(&Model);
  Filter->setFilterKeyColumn(-1);
  Filter->setFilterCaseSensitivity(Qt::CaseInsensitive);
  connect(Search, &QLineEdit::textChanged, Filter,
          &QSortFilterProxyModel::setFilterFixedString);
  auto *Splitter = new FindingPanes(Qt::Vertical, Body);
  Table = new QTableView(Splitter);
  Table->setObjectName(QStringLiteral("packageFindings"));
  Table->setModel(Filter);
  Table->setSelectionBehavior(QAbstractItemView::SelectRows);
  Table->setSelectionMode(QAbstractItemView::SingleSelection);
  Table->setSortingEnabled(true);
  Table->setShowGrid(false);
  Table->verticalHeader()->hide();
  Table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
  for (int I = 0; I < Model.columnCount(); ++I)
    Table->setColumnWidth(
        I, qMax(110, Table->fontMetrics().horizontalAdvance(
                         Model.headerData(I, Qt::Horizontal, Qt::DisplayRole)
                             .toString()) +
                         30));
  Table->horizontalHeader()->setStretchLastSection(true);
  auto *Empty = emptyStateLabel(
      *Table,
      QCoreApplication::translate("neverd::gui::ChooserView", "No results"));
  const auto ShowEmpty = [this, Empty] {
    Empty->setVisible(Model.rowCount() > 0 && Filter->rowCount() == 0);
  };
  connect(Filter, &QAbstractItemModel::modelReset, this, [this, ShowEmpty] {
    ShowEmpty();
    // Select by model index. In a mirrored table, selectRow(0) can miss
    // the first finding while the header is still laying out its columns.
    Table->setCurrentIndex(Filter->index(0, 0));
  });
  connect(Filter, &QAbstractItemModel::rowsRemoved, this, ShowEmpty);
  connect(Filter, &QAbstractItemModel::rowsInserted, this, ShowEmpty);

  Details = new QPlainTextEdit(Splitter);
  Details->setObjectName(QStringLiteral("packageFindingDetails"));
  Details->setReadOnly(true);
  Details->setAccessibleName(tr("Selected finding evidence anchors"));
  Splitter->setStretchFactor(0, 3);
  Splitter->setStretchFactor(1, 1);
  Splitter->setMinimumHeight(Table->sizeHint().height());
  Work->addWidget(Splitter, 1);
  connect(Table->selectionModel(), &QItemSelectionModel::currentChanged, this,
          [this] {
            showFinding();
            updateState();
          });

  auto *ReviewRow = new FlowLayout;
  Disposition = new QComboBox(Body);
  Disposition->setObjectName(QStringLiteral("packageDisposition"));
  Disposition->addItem(tr("Unreviewed"), QStringLiteral("unreviewed"));
  Disposition->addItem(tr("Needs review"), QStringLiteral("needs_review"));
  Disposition->addItem(tr("Accepted risk (analyst assertion)"),
                       QStringLiteral("accepted_risk"));
  Disposition->addItem(tr("False positive (analyst assertion)"),
                       QStringLiteral("false_positive"));
  Apply = new QPushButton(tr("Record disposition"), Body);
  styleCommandButton(*Apply, "rename");
  ReviewRow->addWidget(Disposition);
  ReviewRow->addWidget(Apply);
  Work->addLayout(ReviewRow);
  connect(Apply, &QPushButton::clicked, this, [this] {
    Session.review(selectedFinding()["finding_id"].toString(),
                   selection(Disposition));
  });

  auto *JournalRow = new QHBoxLayout;
  Save = new QPushButton(tr("Save review…"), this);
  Save->setObjectName(QStringLiteral("packageSave"));
  Load = new QPushButton(tr("Load review…"), this);
  Restore = new QPushButton(tr("Restore loaded review"), this);
  Cancel = new QPushButton(tr("Stop worker"), this);
  styleCommandButton(*Save, "save");
  styleCommandButton(*Load, "open");
  styleCommandButton(*Restore, "undo");
  styleCommandButton(*Cancel, "cancel");
  auto *Journal = new FlowLayout;
  for (auto *Button : {Save, Load, Restore})
    Journal->addWidget(Button);
  JournalRow->addLayout(Journal, 1);
  JournalRow->addWidget(Cancel, 0, Qt::AlignBottom);
  Layout->addLayout(JournalRow);
  connect(Save, &QPushButton::clicked, this, &PackageReviewDialog::saveJournal);
  connect(Load, &QPushButton::clicked, this, &PackageReviewDialog::loadJournal);
  connect(Restore, &QPushButton::clicked, this,
          [this] { Session.restore(LoadedJournal); });
  connect(Cancel, &QPushButton::clicked, &Session, &PackageSession::cancel);
  JournalStatus = new QLabel(this);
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
  connect(&Session, &PackageSession::changed, this,
          &PackageReviewDialog::updateState);
  connect(&Session, &PackageSession::artifactsReady, this,
          &PackageReviewDialog::fillArtifacts);
  connect(&Session, &PackageSession::membersReady, this,
          &PackageReviewDialog::fillMembers);
  connect(&Session, &PackageSession::assessmentReady, this,
          &PackageReviewDialog::showAssessment);
  // Return in the filter must not open the file chooser.
  leaveWithoutDefaultButton(*this);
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
  for (auto *Combo :
       {Artifact, RegistryOriginal, RegistryMetadata, RegistryDescriptor})
    fill(Combo, Session.artifacts(), Combo != Artifact);
  Member->clear();
  Model.setRows({});
  Details->clear();
  SavedHead.clear();
  updateState();
}
void PackageReviewDialog::fillMembers() {
  fill(Member, Session.members(), false);
  updateState();
}
void PackageReviewDialog::showAssessment() {
  if (LoadedJournal["package_assessment_id"] ==
          Session.assessment()["package_assessment_id"] &&
      LoadedJournal["review_head_id"] == Session.assessment()["review_head_id"])
    SavedHead = LoadedJournal["review_head_id"].toString();
  Model.setRows(Session.findings());
  showFinding();
  updateState();
}
void PackageReviewDialog::showFinding() {
  const auto Finding = selectedFinding();
  if (Finding.isEmpty())
    Details->clear();
  else
    Details->setPlainText(QString::fromUtf8(
        QJsonDocument(Finding).toJson(QJsonDocument::Indented)));
}
void PackageReviewDialog::updateState() {
  const bool Idle = Session.ready() && !Session.busy();
  const bool HasAssessment =
      !Session.assessment().isEmpty() && !Session.findings().isEmpty();
  CaptureFile->setEnabled(Idle);
  CaptureDirectory->setEnabled(Idle);
  Commit->setEnabled(Idle && !Session.preview().isEmpty());
  Artifact->setEnabled(Idle);
  Container->setEnabled(Idle);
  Member->setEnabled(Idle && selection(Container) != u"root");
  Kind->setEnabled(Idle);
  Registry->setEnabled(Idle);
  Extract->setEnabled(Idle && !selection(Artifact).isEmpty() &&
                      selection(Container) != u"root");
  Analyze->setEnabled(Idle && !manifestID().isEmpty());
  // These belong to the report, not to a filter hit. A search with no
  // matches should not move the splitter or lose the chosen disposition.
  const bool HasRows = Model.rowCount() > 0;
  Details->setVisible(HasRows);
  Disposition->setVisible(HasRows);
  Apply->setVisible(HasRows);
  Apply->setEnabled(Idle && HasAssessment && !selectedFinding().isEmpty());
  Save->setEnabled(!Session.busy() && HasAssessment);
  Load->setEnabled(!Session.busy());
  Restore->setEnabled(Idle && HasAssessment && Session.canRestore() &&
                      !LoadedJournal.isEmpty());
  Cancel->setEnabled(Session.ready() || Session.busy());
  Progress->setVisible(Session.busy());
  if (!Session.error().isEmpty())
    Status->setText(tr("Operation refused: %1").arg(Session.error()));
  else if (Session.busy())
    Status->setText(tr("Reading bounded offline evidence…"));
  else if (!Session.preview().isEmpty())
    Status->setText(tr("Preview: %1 artifacts, %2 bytes. Capture reads local "
                       "bytes; source and names remain private.")
                        .arg(locale().toString(
                            Session.preview()["artifact_count"].toInteger()))
                        .arg(Session.preview()["input_bytes"].toString()));
  else if (HasAssessment)
    Status->setText(
        tr("%1 findings · %2 analyst decisions · partial coverage · head %3")
            .arg(locale().toString(Session.findings().size()))
            .arg(locale().toString(
                Session.assessment()["decision_count"].toInteger()))
            .arg(Session.assessment()["review_head_id"].toString().left(16)));
  else if (Session.ready())
    Status->setText(tr("Select local evidence to preview or assess."));
}
void PackageReviewDialog::saveJournal() {
  const auto Path = QFileDialog::getSaveFileName(
      this, tr("Save local review"), {}, tr("NeverD review (*.ndreview)"));
  if (Path.isEmpty())
    return;
  QString Error;
  JournalStatus->show();
  if (!ReviewJournal::save(Path, Session.journal(), Error)) {
    JournalStatus->setText(tr("Review save refused: %1").arg(Error));
    return;
  }
  SavedHead = Session.assessment()["review_head_id"].toString();
  JournalStatus->setText(
      tr("Saved opaque evidence IDs and analyst assertions locally."));
}
void PackageReviewDialog::loadJournal() {
  const auto Path = QFileDialog::getOpenFileName(
      this, tr("Load local review"), {}, tr("NeverD review (*.ndreview)"));
  if (Path.isEmpty())
    return;
  QString Error;
  JournalStatus->show();
  const auto Journal = ReviewJournal::load(Path, Error);
  if (!Journal) {
    JournalStatus->setText(tr("Review load refused: %1").arg(Error));
    return;
  }
  LoadedJournal = *Journal;
  JournalStatus->setText(
      tr("Loaded %1 assertions. Restore validates the entire chain against the "
         "current assessment; nothing has been applied.")
          .arg(locale().toString(LoadedJournal["decisions"].toArray().size())));
  updateState();
}
bool PackageReviewDialog::discardUnsaved() {
  return Session.assessment()["decision_count"].toInteger() == 0 ||
         Session.assessment()["review_head_id"].toString() == SavedHead ||
         QMessageBox::question(
             this, tr("Unsaved review"),
             tr("Discard unsaved analyst assertions and continue?"),
             QMessageBox::Discard | QMessageBox::Cancel,
             QMessageBox::Cancel) == QMessageBox::Discard;
}
void PackageReviewDialog::done(int Result) {
  if (!discardUnsaved())
    return;
  Session.cancel();
  QDialog::done(Result);
}
} // namespace neverd::gui::web
