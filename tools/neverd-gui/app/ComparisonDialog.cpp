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
#include "DialogReturnKey.h"
#include "FilePathEdit.h"
#include "FlowLayout.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "LoadHeading.h"
#include "ModelessDialog.h"
#include "ScreenRoom.h"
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
#include <QGuiApplication>
#include <QHeaderView>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QLocale>
#include <QMenu>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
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
QWidget *group(QWidget *Parent, std::initializer_list<QPushButton *> Commands) {
  auto *Together = new QWidget(Parent);
  auto *Row = new FlowLayout(Together);
  Row->setHorizontalSpacing(limits::kComparisonCommandSpacing);
  for (auto *Command : Commands)
    Row->addWidget(Command);
  return Together;
}
// Stretching the last section gives all the space to a state or address.
// Instead expand the name or share the space between the two instructions.
// Keep the sections interactive: once a reader sets a text width, leave it.
class ComparisonTable final : public QTableView {
public:
  ComparisonTable(QWidget *Parent, ComparisonModel *Model, const char *Name,
                  std::initializer_list<int> Text)
      : QTableView(Parent), Columns(Text) {
    setObjectName(Name);
    setModel(Model);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setAlternatingRowColors(true);
    setWordWrap(false);
    setShowGrid(false);
    verticalHeader()->hide();
    verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
  }

  void fitText() { Columns.fit(*horizontalHeader(), viewport()->width()); }

protected:
  void resizeEvent(QResizeEvent *Event) override {
    QTableView::resizeEvent(Event);
    fitText();
  }

private:
  TableTextWidths Columns;
};

QString changeList(const QJsonArray &Rows) {
  QStringList Text;
  for (const auto &V : Rows)
    Text << V.toString();
  return Text.join(", ");
}
} // namespace

ComparisonDialog::ComparisonDialog(const QString &Worker,
                                   const QString &PrimaryPath, QWidget *Parent)
    : QDialog(Parent), Session(Worker, this) {
  setObjectName("binaryComparison");
  setWindowTitle(tr("Binary comparison"));
  setWindowFlags((windowFlags() | Qt::WindowMinMaxButtonsHint) &
                 ~Qt::WindowContextHelpButtonHint);
  setWindowIcon(icon("compare"));
  setAttribute(Qt::WA_DeleteOnClose);
  setSizeGripEnabled(true);
  resize(limits::kComparisonInitialWidth, limits::kComparisonInitialHeight);
  setMinimumSize(limits::kComparisonMinimumWidth,
                 limits::kComparisonMinimumHeight);
  const auto Geometry = QSettings().value("comparison/geometry").toByteArray();
  const bool Restored = !Geometry.isEmpty() && restoreGeometry(Geometry);
  if (screen()) {
    // The size it starts at leaves room around the window on a small screen;
    // a size the user chose keeps to the screen and no more.
    const QSize Available = screen()->availableGeometry().size();
    resize(Restored ? size().boundedTo(Available)
                    : fitToScreen(size(), Available));
  }
  // Center the setup form in the saved window, then let the same controls
  // span the review area. Never replace the fields or move keyboard focus.
  Frame = new QGridLayout(this);
  auto *Root = new QVBoxLayout;
  Frame->addLayout(Root, 1, 1);
  Frame->setColumnStretch(1, 4);
  // Give up the side gutters before shortening paths on small screens.
  namespace config = ::neverd::limits::gui_config;
  const int Inset =
      config::kWindowFrameShadowExtent + config::kWorkbenchStyleDialogMargin;
  Frame->setColumnMinimumWidth(1, limits::kComparisonMinimumWidth - 2 * Inset);

  Setup = new QWidget(this);
  auto *Intro = new QVBoxLayout(Setup);
  Intro->setContentsMargins(0, 0, 0, config::kWorkbenchStyleDialogSpacing);
  auto *Title = new QLabel(windowTitle(), Setup);
  auto *Lines = addLoadHeading(*Intro, *Title, QStringLiteral("compare"));
  auto *Hint = label(
      Setup,
      tr("Compare two x86, x64 or AArch64 inputs with the same architecture "
         "and ABI. Matching scores are heuristic."));
  Hint->setProperty("statusLine", true);
  Lines->addWidget(Hint);
  Root->addWidget(Setup);

  auto *Inputs = new QGridLayout;
  Inputs->setSpacing(limits::kComparisonCommandGroupSpacing);
  for (int I = 0; I < 2; ++I) {
    const auto Name = I ? tr("Secondary") : tr("Primary");
    auto *Label = new QLabel(Name, this);
    const auto Prompt = tr("Select %1 input").arg(Name);
    auto *Path = new FilePathEdit(tr("Browse…"), Prompt, this);
    Paths[I] = Path;
    Path->setObjectName(I ? "comparisonSecondary" : "comparisonPrimary");
    Path->setPlaceholderText(I ? tr("New binary or saved project")
                               : tr("Original binary or saved project"));
    Path->setToolTip(
        tr("Select a binary or an NDDB saved project. Saved projects use their "
           "stored load settings and a private working copy."));
    Label->setBuddy(Path);
    Loaders[I] = new QComboBox(this);
    Loaders[I]->setObjectName(I ? "secondaryLoader" : "primaryLoader");
    Loaders[I]->addItem(tr("Auto format"), "");
    Loaders[I]->addItem(tr("Raw x64"), "x86_64");
    Loaders[I]->addItem(tr("Raw x86"), "x86");
    Loaders[I]->addItem(tr("Raw AArch64"), "aarch64");
    Loaders[I]->setAccessibleName(Name + tr(" input format"));
    Bases[I] = new QLineEdit("0x0", this);
    Bases[I]->setObjectName(I ? "secondaryBase" : "primaryBase");
    Bases[I]->setPlaceholderText(tr("Image base"));
    Bases[I]->setAccessibleName(Name + tr(" image base"));
    Bases[I]->setVisible(false);
    Inputs->addWidget(Label, I, 0);
    Inputs->addWidget(Path, I, 1);
    Inputs->addWidget(Loaders[I], I, 2);
    Inputs->addWidget(Bases[I], I, 3);
    connect(Path->Browse, &QToolButton::clicked, this, [this, Path, Prompt] {
      const auto Selected =
          QFileDialog::getOpenFileName(this, Prompt, Path->text());
      if (!Selected.isEmpty())
        Path->setText(Selected);
    });
    if (I == 0)
      Path->setText(PrimaryPath);
    connect(Path, &QLineEdit::textChanged, this, &ComparisonDialog::update);
    connect(Bases[I], &QLineEdit::textChanged, this, &ComparisonDialog::update);
    connect(Loaders[I], &QComboBox::currentIndexChanged, this,
            [this, I](int Index) {
              Bases[I]->setVisible(Index != 0);
              update();
            });
  }
  Inputs->setColumnStretch(1, 1);
  Root->addLayout(Inputs);

  auto *Actions = new FlowLayout;
  Actions->setHorizontalSpacing(limits::kComparisonCommandGroupSpacing);
  Start = new QPushButton(tr("Compare"), this);
  Start->setObjectName("comparisonStart");
  Cancel = new QPushButton(icon("cancel"), tr("Cancel"), this);
  Cancel->setObjectName("comparisonCancel");
  Reopen = new QPushButton(icon("open"), tr("Reopen…"), this);
  Reopen->setObjectName("comparisonReopen");
  Reopen->setToolTip(
      tr("Select both inputs and their original settings, then reopen a saved "
         "comparison. Input hashes and analysis revisions are checked."));
  Save = new QPushButton(icon("save"), tr("Save / export…"), this);
  Regions = new QPushButton(icon("subviews"), tr("Regions…"), this);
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
                        [this](const auto &Side, const auto &Address) {
                          selectFunction(Side, Address);
                          raise();
                          activateWindow();
                        });
              }
              View->show();
              View->raise();
              View->activateWindow();
            });
  DataFlow = new QPushButton(icon("graph"), tr("Dependencies…"), this);
  DataFlow->setObjectName("comparisonFlowReview");
  connect(DataFlow, &QPushButton::clicked, this, [this] {
    if (!FlowView) {
      FlowView = new ComparisonFlowDialog(Session, this);
      connect(FlowView, &ComparisonFlowDialog::inspectFunction, this,
              [this](const auto &Side, const auto &Address) {
                selectFunction(Side, Address);
                raise();
                activateWindow();
              });
    }
    FlowView->show();
    FlowView->raise();
    FlowView->activateWindow();
  });
  auto *SettingsButton = new QToolButton(this);
  SettingsButton->setObjectName("comparisonSettings");
  SettingsButton->setText(tr("Settings"));
  SettingsButton->setCheckable(true);
  // The disclosure of the panel below, which the bare word did not look like
  // among the buttons of the row: its chevron points to the end of the line
  // while the panel is closed and down while it is open, as the Pathfinder's
  // panels' do.
  SettingsButton->setProperty("glyphToggle", true);
  SettingsButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  const auto Disclose = [SettingsButton](bool Open) {
    SettingsButton->setArrowType(Open ? Qt::DownArrow
                                 : SettingsButton->isRightToLeft()
                                     ? Qt::LeftArrow
                                     : Qt::RightArrow);
  };
  Disclose(false);
  connect(SettingsButton, &QToolButton::toggled, SettingsButton, Disclose);
  // Until a comparison exists, Compare is the dialog's default action: it
  // takes the accent, and Return starts it (update).  Afterwards it gives up
  // the key and keeps the accent, as the window's main action: no window is
  // left without one.  It stands with Cancel, apart from the commands on a
  // comparison and from Settings, and the row wraps by those groups where
  // the window is narrow.
  Start->setDefault(true);
  showAsMainAction(*Start);
  for (auto *Command : {Cancel, Reopen, Save, Regions, DataFlow})
    Command->setFlat(true);
  Actions->addWidget(group(this, {Start, Cancel}));
  Actions->addWidget(group(this, {Reopen, Save}));
  Actions->addWidget(group(this, {Regions, DataFlow}));
  Actions->addWidget(SettingsButton);
  Root->addLayout(Actions);
  auto *Settings = new QWidget(this);
  auto *SettingsLayout = new QGridLayout(Settings);
  SettingsLayout->setContentsMargins(0, 0, 0, 0);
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
  SettingsLayout->addWidget(Names, 0, 0);
  SettingsLayout->addWidget(AnalyzeRegions, 0, 1);
  SettingsLayout->addWidget(new QLabel(tr("Minimum similarity"), Settings), 0,
                            2);
  SettingsLayout->addWidget(Threshold, 0, 3);
  SettingsLayout->addWidget(new QLabel(tr("Deadline"), Settings), 0, 4);
  SettingsLayout->addWidget(Timeout, 0, 5);
  SettingsLayout->addWidget(RegionCalls, 1, 1, 1, 3);
  SettingsLayout->addWidget(AnalyzeDataFlow, 2, 0);
  SettingsLayout->addWidget(new QLabel(tr("Functions per input"), Settings), 2,
                            1);
  SettingsLayout->addWidget(FlowFunctions, 2, 2);
  SettingsLayout->addWidget(AnalyzeFlowRegions, 2, 3, 1, 3);
  auto *ProfileLabel = new QLabel(tr("SSA representation"), Settings);
  ProfileLabel->setBuddy(FlowProfile);
  SettingsLayout->addWidget(ProfileLabel, 3, 0);
  SettingsLayout->addWidget(FlowProfile, 3, 1, 1, 3);
  SettingsLayout->addWidget(FlowFragments, 3, 4, 1, 2);
  SettingsLayout->setColumnStretch(6, 1);
  Settings->setVisible(false);
  Root->addWidget(Settings);
  connect(SettingsButton, &QToolButton::toggled, Settings,
          &QWidget::setVisible);

  Summary = label(this);
  Summary->setObjectName("comparisonSummary");
  Root->addWidget(Summary);
  auto *Split = new QSplitter(this);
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
      new ComparisonTable(Inventory, Functions, "comparisonFunctions", {1});
  FunctionTable = List;
  FunctionTable->setSortingEnabled(true);
  FunctionTable->horizontalHeader()->setSectionResizeMode(
      QHeaderView::Interactive);
  FunctionTable->setColumnHidden(0, true);
  FunctionTable->setColumnHidden(2, true);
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
  FunctionTitle =
      label(Details, tr("Select a function to inspect its counterpart."));
  FunctionTitle->setObjectName("comparisonFunctionTitle");
  // On the row of the inventory's filters across the gutter, so the title
  // reads on their line and what follows starts level with the search field.
  FunctionTitle->setMinimumHeight(Side->sizeHint().height());
  DetailsLayout->addWidget(FunctionTitle);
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
  Unmatch = new QPushButton(tr("Unmatch"), Details);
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
              [this](const QString &Which, const QString &Address) {
                selectFunction(Which, Address);
                raise();
                activateWindow();
              });
      connect(ChangesView, &ComparisonChangesDialog::traceCalls, this,
              &ComparisonDialog::showImpact);
    }
    ChangesView->show();
    ChangesView->raise();
    ChangesView->activateWindow();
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
    ValidationView->show();
    ValidationView->raise();
    ValidationView->activateWindow();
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
    ReviewView->show();
    ReviewView->raise();
    ReviewView->activateWindow();
    ReviewView->review(SelectedSide, SelectedSide == "primary"
                                         ? PrimaryAddress
                                         : SecondaryAddress);
  });
  styleCommandButton(*Counterpart, "jump");
  styleCommandButton(*Confirm, "signatures");
  styleCommandButton(*Unmatch, "undefine");
  styleCommandButton(*Remap, "link");
  styleCommandButton(*Undo, "undo");
  styleCommandButton(*Redo, "redo");
  styleCommandButton(*Impact, "graph");
  styleCommandButton(*RetryDetail, "refresh");
  styleCommandButton(*Changes, "compare");
  styleCommandButton(*Reviews, "comment");
  styleCommandButton(*Validate, "extensions_tasks");
  Edits->addWidget(group(PairCommands, {Counterpart}));
  Edits->addWidget(group(PairCommands, {Confirm, Unmatch, Remap}));
  Edits->addWidget(group(PairCommands, {Undo, Redo}));
  Edits->addWidget(group(PairCommands, {Impact, RetryDetail}));
  Edits->addWidget(group(PairCommands, {Changes, Reviews, Validate}));
  DetailsLayout->addWidget(PairCommands);
  auto *Tabs = new QTabWidget(Details);
  Tabs->setElideMode(Qt::ElideRight);
  DetailsLayout->addWidget(Tabs, 1);
  Instructions =
      new ComparisonModel(Session, ComparisonModel::Kind::Instructions, this);
  InstructionTable =
      new ComparisonTable(Tabs, Instructions, "comparisonInstructions", {4, 2});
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
  Tabs->addTab(InstructionTable, icon("text_view"), tr("Disassembly"));
  auto *Graphs = new QWidget(Tabs);
  auto *GraphLayout = new QVBoxLayout(Graphs);
  GraphLayout->setContentsMargins(0, limits::kTabPageControlsTop, 0, 0);
  auto *GraphHeader = new QHBoxLayout;
  auto *GraphStatus = label(
      Graphs,
      tr("Select blocks to follow their counterparts. %1wheel zooms.")
          .arg(QKeySequence(Qt::CTRL).toString(QKeySequence::NativeText)));
  auto *Fit = new QPushButton(tr("Fit graphs"), Graphs);
  styleCommandButton(*Fit, "zoom_fit");
  GraphHeader->addWidget(GraphStatus, 1);
  GraphHeader->addWidget(Fit);
  GraphLayout->addLayout(GraphHeader);
  auto *GraphSplit = new QSplitter(Graphs);
  GraphSplit->setHandleWidth(limits::kPaneGutter);
  const auto AddGraph = [&](const QString &Side, const QString &Title) {
    auto *Pane = new QWidget(GraphSplit);
    auto *Column = new QVBoxLayout(Pane);
    Column->setContentsMargins(0, 0, 0, 0);
    Column->addWidget(new QLabel(Title, Pane));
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
  Source = new ComparisonSourceView(Session, Tabs);
  Tabs->addTab(Source, icon("pseudocode"), tr("Pseudocode"));
  connect(Source, &ComparisonSourceView::instructionSelected, this,
          [this, Tabs](const QString &Side, int Row) {
            const int Column = Side == "secondary" ? 6 : 0;
            const auto Index = Instructions->index(Row, Column);
            if (!Index.isValid())
              return;
            Tabs->setCurrentWidget(InstructionTable);
            InstructionTable->setCurrentIndex(Index);
            InstructionTable->scrollTo(Index,
                                       QAbstractItemView::PositionAtCenter);
            InstructionTable->setFocus();
          });
  Review->setWidget(Details);
  Split->setHandleWidth(limits::kPaneGutter);
  Split->setChildrenCollapsible(false);
  Split->setStretchFactor(0, 1);
  Split->setStretchFactor(1, 2);
  Split->setSizes({400, 850});
  auto *Footer = new QHBoxLayout;
  Status = label(this, tr("Starting comparison worker…"));
  Status->setObjectName("comparisonStatus");
  Status->setProperty("statusLine", true);
  Progress = new QProgressBar(this);
  Progress->setTextVisible(false);
  Progress->setVisible(false);
  Footer->addWidget(Status, 1);
  Footer->addWidget(Progress);
  Root->addLayout(Footer);

  // Keep the accent on Compare, not on each button the keyboard reaches.
  for (auto *B : findChildren<QPushButton *>())
    B->setAutoDefault(false);
  connect(Start, &QPushButton::clicked, this, [this] { run(); });
  connect(Cancel, &QPushButton::clicked, &Session, &ComparisonSession::cancel);
  connect(Reopen, &QPushButton::clicked, this, [this] {
    const auto P = QFileDialog::getOpenFileName(
        this, tr("Reopen comparison"), SavedPath,
        tr("NeverD comparison (*.nddiff);;JSON (*.json)"));
    if (!P.isEmpty()) {
      SavedPath = P;
      run(P);
    }
  });
  connect(Save, &QPushButton::clicked, this, [this] {
    const auto P = QFileDialog::getSaveFileName(
        this, tr("Save comparison"),
        SavedPath.isEmpty() ? "comparison.nddiff" : SavedPath,
        tr("NeverD comparison (*.nddiff)"));
    if (!P.isEmpty()) {
      SavedPath = P;
      Session.command("comparison_save", {{"path", P}});
    }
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
          [this](const QModelIndex &I) {
            const auto R = Functions->row(I.row());
            if (!R.isEmpty())
              selectFunction(Side->currentData().toString(),
                             R["address"].toString());
          });
  activateOnReturn(*InstructionTable);
  connect(InstructionTable, &QTableView::activated, this,
          [this](const QModelIndex &I) {
            const auto R = Instructions->row(I.row());
            const bool Secondary = I.column() > 3;
            const auto Operand =
                R[Secondary ? "secondary" : "primary"].toObject();
            const auto Target = Operand["callee"].toString();
            if (!Target.isEmpty())
              selectFunction(Secondary ? "secondary" : "primary", Target);
          });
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
    clearPair();
    Instructions->clear();
    FunctionTitle->setText(tr("Select a function to inspect its counterpart."));
  });
  connect(&Session, &ComparisonSession::failed, Status, &QLabel::setText);
  connect(&Session, &ComparisonSession::saved, this,
          [this](const auto &P) { Status->setText(tr("Saved %1").arg(P)); });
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
  Paths[PrimaryPath.isEmpty() ? 0 : 1]->setFocus();
  update();
}
void ComparisonDialog::run(const QString &Restore) {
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
  RestoreSettings = !Restore.isEmpty();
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
void ComparisonDialog::update() {
  const bool Idle = Session.ready() && !Session.busy();
  const bool Shown = !Session.revision().isEmpty();
  Setup->setVisible(!Shown);
  Summary->setVisible(Shown);
  if (Results->isHidden() == Shown) {
    Results->setVisible(Shown);
    for (const int Edge : {0, 2}) {
      Frame->setColumnStretch(Edge, Shown ? 0 : 1);
      Frame->setRowStretch(Edge, Shown ? 0 : 1);
    }
  }
  Start->setEnabled(Idle && !Paths[0]->text().isEmpty() &&
                    !Paths[1]->text().isEmpty());
  Reopen->setEnabled(Start->isEnabled());
  Cancel->setVisible(Session.cancellable() || Session.cancelRequested());
  Cancel->setEnabled(Session.cancellable() && !Session.cancelRequested());
  for (auto *Command : {Save, Regions, DataFlow}) {
    Command->setVisible(Shown);
    Command->setEnabled(Idle && Shown);
  }
  const auto &S = Session.summary();
  if (RestoreSettings && Idle) {
    RestoreSettings = false;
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
  // A start that brought a comparison names what is shown from now on.  One
  // that failed or was cancelled left its message and the earlier comparison,
  // or none, and Return in an input may try again.
  if (Starting && Session.busy()) {
    Began = true;
  } else if (Starting) {
    if (Began && Session.operationMessage().isEmpty() &&
        !Session.revision().isEmpty())
      Compared = Started;
    Starting = Began = false;
  }
  // With a comparison to review, Return in its filter or tables must not
  // start another.
  Start->setDefault(!Shown);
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
        PendingInputs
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
  if (Idle && !Session.operationMessage().isEmpty())
    Status->setText(Session.operationMessage());
}
void ComparisonDialog::inventory() {
  Functions->setQuery({{"side", Side->currentData().toString()},
                       {"kind", Kind->currentData().toString()},
                       {"search", Search->text()}});
}
void ComparisonDialog::showImpact(const QString &Side, const QString &Address) {
  if (!ImpactView) {
    ImpactView = new ComparisonImpactDialog(Session, this);
    connect(ImpactView, &ComparisonImpactDialog::inspectFunction, this,
            [this](const QString &Which, const QString &Entry) {
              selectFunction(Which, Entry);
              raise();
              activateWindow();
            });
  }
  ImpactView->show();
  ImpactView->raise();
  ImpactView->activateWindow();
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
void ComparisonDialog::selectFunction(QString Which, QString Address) {
  if (Address.isEmpty() || Session.busy())
    return;
  SelectedSide = Which;
  const bool Refresh = DetailStopped;
  clearPair();
  Source->setFunctions({}, {});
  FunctionTitle->setText(tr("Loading %1…").arg(Address));
  Instructions->setQuery(
      {{"side", Which}, {"address", Address}, {"refresh", Refresh}});
  update();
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
  FunctionTitle->setText(tr("%1 %2  ↔  %3 %4")
                             .arg(A["name"].toString(), PrimaryAddress,
                                  B["name"].toString(), SecondaryAddress));
  if (Stopped)
    FunctionTitle->setText(
        FunctionTitle->text() +
        tr(" (difference %1)").arg(Page["state"].toString().replace('_', ' ')));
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
                .arg(E["step"].toString(), E["explanation"].toString())
                .arg(E["identity_only"].toBool()
                         ? tr("not applicable")
                         : QString::number(E["similarity"].toDouble() * 100,
                                           'f', 1) +
                               "%")
                .arg(E["confidence"].toDouble() * 100, 0, 'f', 1)
                .arg(ChangeText)
                .arg(E["confirmed"].toBool() ? tr("yes") : tr("no"),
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
    showModelessDialog(Picker, this);
    return;
  }
  Session.command("comparison_override",
                  {{"kind", Kind}, {"primary", A}, {"secondary", B}});
}
void ComparisonDialog::closeEvent(QCloseEvent *Event) {
  QSettings().setValue("comparison/geometry", saveGeometry());
  QDialog::closeEvent(Event);
}
QStringList ComparisonDialog::inputs() const {
  QStringList Named;
  for (int I = 0; I < 2; ++I)
    Named << Paths[I]->text() << Loaders[I]->currentData().toString()
          << Bases[I]->text();
  return Named;
}
void ComparisonDialog::keyPressEvent(QKeyEvent *Event) {
  const bool Return =
      (Event->key() == Qt::Key_Return || Event->key() == Qt::Key_Enter) &&
      (Event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier;
  if (!Return) {
    QDialog::keyPressEvent(Event);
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
