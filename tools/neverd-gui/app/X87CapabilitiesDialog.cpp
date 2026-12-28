//===- X87CapabilitiesDialog.cpp - Inspect x87 support
//---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Uses the normal dispatcher to inspect static support, without loading or
/// executing a binary or interpreting decode availability as qualification.
//===----------------------------------------------------------------------===//

#include "X87CapabilitiesDialog.h"

#include "../Config.h"
#include "BidiText.h"
#include "ChooserView.h"
#include "DiagnosticText.h"
#include "DialogReturnKey.h"
#include "EmptyState.h"
#include "Icons.h"
#include "KeepTranslated.h"
#include "QueryService.h"
#include "RecordDetails.h"
#include "ReportTable.h"
#include "WorkbenchStyle.h"
#include "X87CapabilitiesModel.h"

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStringList>
#include <QTextDocument>
#include <QVBoxLayout>

namespace neverd::gui {
X87CapabilitiesDialog::X87CapabilitiesDialog(QueryService &Service,
                                             QWidget *Parent)
    : QDialog(Parent), Queries(Service), Model(new X87CapabilitiesModel(this)),
      Filter(new QSortFilterProxyModel(this)) {
  setObjectName("x87Capabilities");
  setWindowIcon(icon("help"));
  auto *Layout = new QVBoxLayout(this);
  Profiles = new QWidget(this);
  auto *ProfileLayout = new QVBoxLayout(Profiles);
  ProfileLayout->setContentsMargins(0, 0, 0, 0);
  auto *Intro = new QLabel(Profiles);
  Intro->setTextFormat(Qt::PlainText);
  Intro->setWordWrap(true);
  Intro->setProperty("statusLine", true);
  ProfileLayout->addWidget(Intro);
  auto *Dimensions = new QGridLayout;
  const struct {
    const char *Key;
    const char *Label;
  } Fields[] = {{"source_mode", QT_TR_NOOP("&Source mode:")},
                {"abi", QT_TR_NOOP("Source &ABI:")},
                {"state_path", QT_TR_NOOP("State &path:")},
                {"consumer", QT_TR_NOOP("&Consumer:")},
                {"backend", QT_TR_NOOP("&Backend:")},
                {"destination", QT_TR_NOOP("&Destination:")}};
  int Position = 0;
  for (const auto &Field : Fields) {
    auto *Selector = new QComboBox(Profiles);
    Selector->setObjectName(QString::fromLatin1(Field.Key));
    Selector->setSizeAdjustPolicy(
        QComboBox::AdjustToMinimumContentsLengthWithIcon);
    Selector->setMinimumContentsLength(14);
    Selector->setEnabled(false);
    auto *Label = new QLabel(Profiles);
    keepTranslated(
        *Label, [Label, Source = Field.Label] { Label->setText(tr(Source)); });
    Label->setBuddy(Selector);
    Dimensions->addWidget(Label, Position / 3 * 2, Position % 3);
    Dimensions->addWidget(Selector, Position / 3 * 2 + 1, Position % 3);
    Selectors.insert(QString::fromLatin1(Field.Key), Selector);
    connect(Selector, &QComboBox::currentIndexChanged, this,
            &X87CapabilitiesDialog::selectDimensions);
    ++Position;
  }
  ProfileLayout->addLayout(Dimensions);
  Layout->addWidget(Profiles);
  Search = makeFilterEdit(this);
  Search->installEventFilter(this);
  Search->setFocus();
  Search->setObjectName("x87Filter");
  Layout->addWidget(Search);
  Status = new QLabel(this);
  Status->setObjectName("x87Status");
  Status->setWordWrap(true);
  Status->setTextFormat(Qt::PlainText);
  Status->setTextInteractionFlags(Qt::TextSelectableByMouse);
  Layout->addWidget(Status);
  Split = new QSplitter(Qt::Vertical, this);
  Split->setChildrenCollapsible(false);
  Layout->addWidget(Split, 1);
  Filter->setSourceModel(Model);
  Filter->setFilterKeyColumn(-1);
  Filter->setFilterRole(Qt::UserRole);
  Filter->setFilterCaseSensitivity(Qt::CaseInsensitive);
  Table = new ReportTable(Split, Filter, "x87Forms", {5});
  Table->setTabKeyNavigation(false);
  Empty = emptyStateLabel(*Table, {}, rowIcon("search_text"));
  Details = new RecordDetails(Split);
  Details->setObjectName("x87Details");
  Details->setProperty("readPanel", true);
  Details->document()->setDocumentMargin(0);
  Details->setTabChangesFocus(true);
  Split->setStretchFactor(0, 3);
  Split->setStretchFactor(1, 2);
  connect(Search, &QLineEdit::textChanged, this, [this](const QString &Text) {
    Filter->setFilterFixedString(Text);
    updateResults();
  });
  connect(Table->selectionModel(), &QItemSelectionModel::currentRowChanged,
          this, &X87CapabilitiesDialog::showDetails);
  auto *Buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  Reload = new QPushButton(Buttons);
  Reload->setObjectName("x87Reload");
  styleCommandButton(*Reload, "refresh");
  Reload->setEnabled(false);
  Buttons->addButton(Reload, QDialogButtonBox::ActionRole);
  connect(Reload, &QPushButton::clicked, this, &X87CapabilitiesDialog::refresh);
  connect(Buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  // An inventory to read: Return in its filter is no reason to fetch it
  // again, and the one thing to do with it afterwards is close it.
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*Buttons->button(QDialogButtonBox::Close));
  Layout->addWidget(Buttons);
  keepTranslated(*this, [this, Intro] {
    setWindowTitle(tr("x87 support"));
    Intro->setText(tr("Inspect support for an instruction and execution "
                      "profile. Numerical results and architectural "
                      "state are qualified separately."));
    Search->setPlaceholderText(tr("Filter instructions, operands or support…"));
    Search->setAccessibleName(tr("Filter x87 instructions"));
    Table->setAccessibleName(tr("x87 instruction support"));
    Empty->setText(ChooserView::tr("No results"));
    Details->setAccessibleName(
        tr("Selected instruction requirements and limits"));
    Reload->setText(tr("&Reload"));
    // The labels may change; the coverage join always uses the original keys.
    for (auto *Selector : Selectors)
      for (int I = 0; I < Selector->count(); ++I)
        Selector->setItemText(
            I, Model->reportText(Selector->itemData(I).toString()));
    Model->retranslate();
    updateResults(/*DimensionsChanged=*/true);
  });
}

X87CapabilitiesDialog::~X87CapabilitiesDialog() {
  Queries.unsubscribeOwner(this);
}

QSize X87CapabilitiesDialog::sizeHint() const {
  // Keep the filter legible when only a worker status and the actions remain.
  return QDialog::sizeHint().expandedTo(
      QSize(::neverd::limits::gui_config::kMainWindowInputDialogWidth, 0));
}

void X87CapabilitiesDialog::setProviderAvailable(bool IsConnected,
                                                 bool IsSupported) {
  if (ProviderKnown && Connected == IsConnected && Supported == IsSupported)
    return;
  ProviderKnown = true;
  Connected = IsConnected;
  Supported = IsSupported;
  refresh();
}

void X87CapabilitiesDialog::refresh() {
  const auto Current = ++Generation;
  Queries.unsubscribeOwner(this);
  Model->clear();
  Empty->hide();
  Details->clearRecord();
  for (auto *Selector : Selectors)
    Selector->setEnabled(false);
  Reload->setEnabled(Connected && Supported);
  Failure.clear();
  InvalidReport = false;
  updateResults();
  if (!Connected || !Supported)
    return;
  Queries.subscribe(
      {"x87_capabilities", {}}, this,
      [this, Current](const QJsonObject &Response) {
        if (Current != Generation)
          return;
        if (Response.value("status") != QLatin1String("ok")) {
          const auto Error = Response.value("error").toObject();
          Failure = Error.value("message").toString(
              Response.value("status").toString());
          updateResults();
          return;
        }
        QString Error;
        if (!Model->setReport(Response.value("payload").toObject(), Error)) {
          InvalidReport = true;
          updateResults();
          return;
        }
        const QJsonObject Defaults{
            {"source_mode", "x86-64"},       {"abi", "system-v"},
            {"state_path", "owned-context"}, {"consumer", "concrete"},
            {"backend", "portable"},         {"destination", "arm64"}};
        for (auto It = Selectors.begin(); It != Selectors.end(); ++It) {
          const QSignalBlocker Block(It.value());
          auto Previous = It.value()->currentData().toString();
          if (Previous.isEmpty())
            Previous = Defaults.value(It.key()).toString();
          It.value()->clear();
          for (const auto &Code : Model->values(It.key())) {
            It.value()->addItem(Model->reportText(Code), Code);
            It.value()->setItemData(It.value()->count() - 1, Code,
                                    Qt::ToolTipRole);
          }
          const int Index = It.value()->findData(Previous);
          if (Index >= 0)
            It.value()->setCurrentIndex(Index);
          It.value()->setEnabled(true);
        }
        selectDimensions();
        if (!Sized) {
          Table->fitLeadingColumns(Filter->columnCount() - 1);
          Sized = true;
        }
      });
}

void X87CapabilitiesDialog::selectDimensions() {
  QJsonObject Dimensions;
  for (auto It = Selectors.cbegin(); It != Selectors.cend(); ++It) {
    const auto Code = It.value()->currentData().toString();
    It.value()->setToolTip(Code);
    Dimensions.insert(It.key(), Code);
  }
  Model->setDimensions(Dimensions);
  updateResults(/*DimensionsChanged=*/true);
}

bool X87CapabilitiesDialog::eventFilter(QObject *Object, QEvent *Event) {
  if (Object == Search && Event->type() == QEvent::KeyPress) {
    auto *Key = static_cast<QKeyEvent *>(Event);
    if ((Key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
      switch (Key->key()) {
      case Qt::Key_Up:
      case Qt::Key_Down:
      case Qt::Key_PageUp:
      case Qt::Key_PageDown:
        QApplication::sendEvent(Table, Event);
        return true;
      }
    }
  }
  return QDialog::eventFilter(Object, Event);
}

void X87CapabilitiesDialog::updateResults(bool DimensionsChanged) {
  // The filter remains editable while the worker is unavailable. Only a
  // loaded inventory can have no matches; keep connection errors intact.
  const int Total = Model->rowCount();
  // Reserve the inventory during a reload. An unavailable provider, unlike
  // a filter miss, has no profile or table to inspect.
  const bool Inventory =
      Connected && Supported && !InvalidReport && Failure.isNull();
  if (Inventory && !testAttribute(Qt::WA_Resized))
    resize(fontMetrics().averageCharWidth() * 130, fontMetrics().height() * 40);
  Profiles->setVisible(Inventory);
  Split->setVisible(Inventory);
  Status->setAlignment(Inventory ? Qt::AlignLeading | Qt::AlignVCenter
                                 : Qt::AlignCenter);
  if (!Total) {
    if (!ProviderKnown)
      Status->setText(tr("Waiting for the analysis worker."));
    else if (!Connected)
      Status->setText(tr("The analysis worker is disconnected."));
    else if (!Supported)
      Status->setText(
          tr("This engine does not provide an x87 support report."));
    else if (InvalidReport)
      Status->setText(X87CapabilitiesModel::incompatibleReport());
    else if (!Failure.isNull())
      Status->setText(tr("Could not load x87 support: %1")
                          .arg(workerDiagnostic("x87_capabilities", Failure)));
    else
      Status->setText(tr("Loading x87 support…"));
    return;
  }
  const int Shown = Filter->rowCount();
  const auto Count =
      Shown == Total
          ? QString::number(Total)
          : leftToRight(QStringLiteral("%1 / %2").arg(Shown).arg(Total));
  Status->setText(tr("%1 instruction forms. Static inventory; no host probe, "
                     "execution or proof.")
                      .arg(Count));
  Empty->setVisible(!Shown);
  if (Shown && !Table->currentIndex().isValid())
    Table->setCurrentIndex(Filter->index(0, 0));
  else if (DimensionsChanged)
    showDetails();
}

void X87CapabilitiesDialog::showDetails() {
  const auto Index = Filter->mapToSource(Table->currentIndex());
  if (!Index.isValid()) {
    Details->clearRecord();
    if (Model->rowCount())
      Details->setPlainText(
          tr("Select an instruction to inspect its requirements. "
             "Clear the filter if no forms are visible."));
    return;
  }
  const auto Form = Model->form(Index.row());
  const auto Cell = Model->capability(Index.row());
  const auto Path = Model->sourcePath();
  const auto &Report = Model->report();
  const auto Display = [](const QJsonValue &Value) {
    return X87CapabilitiesModel::reportText(Value.toString());
  };
  QStringList Lines;
  if (Cell.isEmpty()) {
    Lines << tr("This combination is not listed; it is unsupported.");
  } else {
    const auto Tests = Cell.value("test_sources").toString();
    Lines << tr("Reason: %1").arg(Display(Cell.value("reason")))
          << tr("Requirements: %1").arg(Display(Cell.value("requirements")))
          << tr("Regression sources: %1")
                 .arg(Tests == QLatin1String("none")
                          ? X87CapabilitiesModel::reportText(Tests)
                          : Tests);
  }
  Lines << QString();
  if (Path.isEmpty()) {
    Lines << tr("This source mode / ABI / state path is not listed.");
  } else {
    Lines << tr("Source path available: %1; default for this ABI: %2")
                 .arg(Path.value("available").toBool() ? tr("Yes") : tr("No"),
                      Path.value("default_path").toBool() ? tr("Yes")
                                                          : tr("No"))
          << tr("long double: %1").arg(Display(Path.value("long_double")))
          << tr("Call contract: %1").arg(Display(Path.value("call_contract")));
  }
  const QStringList Footnotes{Display(Report.value("precision")),
                              Display(Report.value("evidence")),
                              Display(Report.value("matrix_contract"))};
  Details->setRecord(Form.value("id").toString(), QStringLiteral("\n"),
                     Lines.join(QLatin1Char('\n')),
                     QStringLiteral("\n\n") +
                         Footnotes.join(QLatin1Char('\n')));
}
} // namespace neverd::gui
