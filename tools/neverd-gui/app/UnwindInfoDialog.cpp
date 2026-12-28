//===- UnwindInfoDialog.cpp - Exact-PC unwind inspection ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve the loader query's source scopes through the read dispatcher.
//===----------------------------------------------------------------------===//

#include "UnwindInfoDialog.h"

#include "DialogReturnKey.h"
#include "Icons.h"
#include "LoadHeading.h"
#include "QueryService.h"
#include "UnwindInfoWords.h"
#include "WorkbenchStyle.h"

#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStringList>
#include <QTextDocument>
#include <QVBoxLayout>

namespace neverd::gui {
namespace {
using namespace unwind_info;

// lupdate collects a table's words from the source files that include it,
// and this file reaches UnwindInfo.def otherwise only through
// UnwindInfoWords.h, a header.  Included again here with its entries left
// empty, the table puts the dialog's words in the catalogs.
#include "UnwindInfo.def"

QString translated(const char *Text) {
  return QCoreApplication::translate(kContext, Text);
}

QString sourceText(const QJsonValue &Value) {
  if (Value.isNull())
    return translated(kAbsentSource);
  if (!Value.isObject())
    return translated(kInvalidReport);
  const auto Source = Value.toObject();
  const auto State = Source.value(kStatus);
  if (!State.isString() || State.toString().isEmpty())
    return translated(kInvalidReport);
  if (State == QLatin1String(kKnown) && !Source.value(kKind).isString())
    return translated(kInvalidReport);
  QStringList Lines{translated(kStatusLine).arg(State.toString())};
  // Retain the engine's vocabulary, including future statuses. Presentation
  // never turns an unknown state or an absent source into unsigned state.
  const auto Append = [&](const char *Field, const char *Label) {
    const auto FieldValue = Source.value(Field);
    if (FieldValue.isString())
      Lines.append(translated(Label).arg(FieldValue.toString()));
  };
  if (State == QLatin1String(kKnown)) {
    Append(kKind, kKindLine);
    Append(kKey, kKeyLine);
    Append(kRecipe, kRecipeLine);
    Append(kSigningPC, kSigningPCLine);
  }
  Append(kDiagnostic, kDiagnosticLine);
  return Lines.join(QLatin1String(kLineSeparator));
}
} // namespace

UnwindInfoDialog::UnwindInfoDialog(QueryService &Service, Address PC,
                                   QWidget *Parent)
    : WrappingDialog(Parent), Queries(&Service), QueryPC(PC),
      Epoch(Service.sessionEpoch()), Project(Service.projectId()),
      Revision(Service.revision()), Intro(new QLabel(translated(kIntro), this)),
      Status(new QLabel(this)), Sources(new QWidget(this)),
      Dwarf(new QPlainTextEdit(Sources)), Compact(new QPlainTextEdit(Sources)),
      Instruction(new QPlainTextEdit(Sources)),
      Reload(new QPushButton(translated(kRefresh), this)) {
  setObjectName(kDialogObject);
  setWindowTitle(translated(kTitle).arg(hexAddress(QueryPC)));
  setWindowIcon(icon(kIcon));
  resize(fontMetrics().averageCharWidth() * kWidthCharacters,
         fontMetrics().height() * kStatusHeightLines);
  auto *Layout = new QVBoxLayout(this);
  Intro->setProperty("statusLine", true);
  Intro->setTextFormat(Qt::PlainText);
  Intro->setWordWrap(true);
  Layout->addWidget(Intro);
  Status->setObjectName(kStatusObject);
  Status->setText(translated(kDisconnected));
  Status->setTextFormat(Qt::PlainText);
  Status->setWordWrap(true);
  Status->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                  Qt::TextSelectableByKeyboard);
  Layout->addWidget(Status);
  auto *Sections = new QVBoxLayout(Sources);
  Sections->setContentsMargins(0, 0, 0, 0);
  Sections->setSpacing(Layout->spacing() / 2);
  const auto AddSource = [&](QPlainTextEdit *View, const char *Title,
                             const char *Object, const QString &Glyph) {
    auto *Heading = new QWidget(Sources);
    auto *Row = new QVBoxLayout(Heading);
    Row->setContentsMargins(0, Sections->count() ? Sections->spacing() : 0, 0,
                            0);
    auto *Label = new QLabel(translated(Title), Heading);
    Label->setTextFormat(Qt::PlainText);
    Label->setWordWrap(true);
    Label->setBuddy(View);
    View->setObjectName(Object);
    View->setAccessibleName(translated(Title));
    View->setReadOnly(true);
    View->setProperty("readPanel", true);
    View->document()->setDocumentMargin(0);
    View->setTabChangesFocus(true);
    addLoadHeading(*Row, *Label, Glyph);
    Sections->addWidget(Heading);
    // Share the height by report lines, leaving room for each panel's
    // insets. A short status shouldn't push a longer recipe out of view.
    Sections->addWidget(View, View->blockCount() + 1);
    connect(View, &QPlainTextEdit::blockCountChanged, Sections,
            [Sections, View](int Lines) {
              Sections->setStretchFactor(View, Lines + 1);
            });
    return Heading;
  };
  AddSource(Dwarf, kDwarfTitle, kDwarfObject, QStringLiteral("dwarf_file"));
  InstructionHeading =
      AddSource(Instruction, kInstructionTitle, kInstructionObject,
                QStringLiteral("jump_disassembly"));
  Instruction->hide();
  InstructionHeading->hide();
  AddSource(Compact, kCompactTitle, kCompactObject,
            QStringLiteral("view_details"));
  setTabOrder({Dwarf, Instruction, Compact});
  Layout->addWidget(Sources, 1);
  setReportVisible(false);
  auto *Buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  Reload->setObjectName(kRefreshObject);
  styleCommandButton(*Reload, QStringLiteral("refresh"));
  Reload->setEnabled(false);
  Buttons->addButton(Reload, QDialogButtonBox::ActionRole);
  connect(Buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(Reload, &QPushButton::clicked, this, &UnwindInfoDialog::refresh);
  // A report to read: Return fetches nothing again, and Close is the way on.
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*Buttons->button(QDialogButtonBox::Close));
  Layout->addWidget(Buttons);
  connect(&Service, &QueryService::contextChanged, this,
          &UnwindInfoDialog::contextChanged);
  connect(&Service, &QObject::destroyed, this, [this] {
    Queries = nullptr;
    clear();
    Reload->setEnabled(false);
    Status->setText(translated(kDisconnected));
  });
}

UnwindInfoDialog::~UnwindInfoDialog() {
  if (Queries)
    Queries->unsubscribeOwner(this);
}

bool UnwindInfoDialog::sameProgram() const {
  return Queries && Epoch == Queries->sessionEpoch() &&
         Project == Queries->projectId();
}

void UnwindInfoDialog::setReportVisible(bool Visible) {
  // Only grow the initial status window. Refresh must not collapse a report
  // or undo a size the user chose while the request was in flight.
  if (Visible && height() == fontMetrics().height() * kStatusHeightLines)
    resize(width(), fontMetrics().height() * kHeightLines);
  Intro->setVisible(Visible);
  Sources->setVisible(Visible);
  Status->setAlignment(Visible ? Qt::AlignLeading | Qt::AlignVCenter
                               : Qt::AlignCenter);
}

void UnwindInfoDialog::clear() {
  ++Generation;
  if (Queries)
    Queries->unsubscribeOwner(this);
  setReportVisible(false);
  Instruction->clear();
  Instruction->hide();
  InstructionHeading->hide();
  Dwarf->clear();
  Compact->clear();
}

void UnwindInfoDialog::contextChanged() {
  if (!sameProgram()) {
    clear();
    Reload->setEnabled(false);
    Status->setText(translated(kProgramChanged));
    return;
  }
  if (Revision != Queries->revision()) {
    Revision = Queries->revision();
    refresh();
  }
}

void UnwindInfoDialog::setProviderAvailable(bool IsConnected,
                                            bool IsSupported) {
  if (Connected == IsConnected && Supported == IsSupported)
    return;
  Connected = IsConnected;
  Supported = IsSupported;
  refresh();
}

void UnwindInfoDialog::refresh() {
  clear();
  Reload->setEnabled(sameProgram() && Connected && Supported);
  if (!sameProgram()) {
    Status->setText(translated(kProgramChanged));
    return;
  }
  if (!Connected) {
    Status->setText(translated(kDisconnected));
    return;
  }
  if (!Supported) {
    Status->setText(translated(kUnavailable));
    return;
  }
  Status->setText(translated(kLoading));
  const auto Current = Generation;
  Queries->subscribe(
      {kOperation,
       {{kAddress, hexAddress(QueryPC)}},
       QueryService::QuerySpec::Exact,
       Revision},
      this, [this, Current](const QJsonObject &Response) {
        if (Current != Generation || !sameProgram() ||
            Revision != Queries->revision())
          return;
        if (Response.value(kStatus) != QLatin1String(kOK)) {
          Status->setText(translated(kFailed).arg(
              Response.value(kError).toObject().value(kMessage).toString(
                  Response.value(kStatus).toString())));
          return;
        }
        present(Response.value(kPayload));
      });
}

void UnwindInfoDialog::present(const QJsonValue &Value) {
  if (Value.isNull()) {
    Status->setText(translated(kNoFrame));
    return;
  }
  if (!Value.isObject()) {
    Status->setText(translated(kInvalidReport));
    return;
  }
  const auto Frame = Value.toObject();
  if (!Frame.contains(kReturnAddress)) {
    Status->setText(translated(kLegacy));
    return;
  }
  const auto Report = Frame.value(kReturnAddress).toObject();
  const auto PC = addressValue(Report.value(kQueryPC));
  const auto Begin = addressValue(Frame.value(kBegin));
  const auto End = addressValue(Frame.value(kEnd));
  if (!PC || *PC != QueryPC || !Begin || !End || *Begin >= *End ||
      QueryPC < *Begin || QueryPC >= *End || !Report.contains(kDwarfState) ||
      !Report.contains(kCompactRecipe)) {
    Status->setText(translated(kInvalidReport));
    return;
  }
  Status->setText(
      translated(kFrameRange).arg(hexAddress(*Begin), hexAddress(*End)));
  Dwarf->setPlainText(sourceText(Report.value(kDwarfState)));
  if (Report.contains(kInstructionState)) {
    Instruction->setPlainText(sourceText(Report.value(kInstructionState)));
    Instruction->show();
    InstructionHeading->show();
  }
  Compact->setPlainText(sourceText(Report.value(kCompactRecipe)));
  setReportVisible(true);
  // While hidden, a panel can scroll past its first line if a fallback
  // font needs more height than the initial viewport. Reveal the status
  // once per new report, never on a resize or a change of focus.
  for (auto *View : {Dwarf, Instruction, Compact})
    View->ensureCursorVisible();
}
} // namespace neverd::gui
