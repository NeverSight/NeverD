//===- FindInViewDialog.cpp - Search the originating pane -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Search loaded text without changing the analysis or following dialog focus.
//===----------------------------------------------------------------------===//

#include "FindInViewDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "CodeView.h"
#include "FlowLayout.h"
#include "IconLabel.h"
#include "Icons.h"
#include "KeepTranslated.h"
#include "ListingView.h"
#include "ShortcutHint.h"
#include "WorkbenchStyle.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace neverd::gui {
namespace {
// A wrapping QLabel can prefer two short lines even when the whole scope
// fits beside its icon. Give it one line until the window really narrows.
class ScopeLabel final : public QLabel {
public:
  using QLabel::QLabel;

  QSize sizeHint() const override {
    return fontMetrics().size(Qt::TextSingleLine, text());
  }
};
} // namespace

FindInViewDialog::FindInViewDialog(QWidget *parent)
    : WrappingDialog(parent), Input(new QLineEdit(this)),
      MatchCase(new QCheckBox(this)), WholeWords(new QCheckBox(this)),
      Wrap(new QCheckBox(this)), ScopeIcon(new IconLabel({}, this)),
      Scope(new ScopeLabel(this)), Status(new QLabel(this)),
      Boundary(new QLabel(this)),
      Relax(makeRowTool(this, rowIcon(QStringLiteral("undo")))),
      Previous(new QPushButton(this)), Next(new QPushButton(this)) {
  setObjectName(QStringLiteral("findInViewDialog"));
  setWindowFlag(Qt::Tool);
  setWindowIcon(icon(QStringLiteral("search_text")));
  setAttribute(Qt::WA_DeleteOnClose);
  Input->setObjectName(QStringLiteral("findInViewText"));
  Input->setClearButtonEnabled(true);
  MatchCase->setObjectName(QStringLiteral("findInViewCase"));
  WholeWords->setObjectName(QStringLiteral("findInViewWords"));
  Wrap->setObjectName(QStringLiteral("findInViewWrap"));
  Wrap->setChecked(true);
  Status->setObjectName(QStringLiteral("findInViewStatus"));
  Status->setTextFormat(Qt::PlainText);
  Status->setProperty("statusLine", true);
  Boundary->setObjectName(QStringLiteral("findInViewBoundary"));
  Boundary->setTextFormat(Qt::PlainText);
  // No further match in this direction. Keep the count in its own ink.
  Boundary->setProperty("statusTone", QStringLiteral("miss"));
  Boundary->hide();
  ScopeIcon->setObjectName(QStringLiteral("findInViewScopeIcon"));
  Scope->setObjectName(QStringLiteral("findInViewScope"));
  Scope->setTextFormat(Qt::PlainText);
  Scope->setWordWrap(true);
  Scope->setProperty("statusLine", true);
  Previous->setObjectName(QStringLiteral("findInViewPrevious"));
  Next->setObjectName(QStringLiteral("findInViewNext"));
  // Adjusting a search by pointer must not interrupt a mid-query edit.
  // Leave every option reachable by Tab and Space.
  for (auto *option : {MatchCase, WholeWords, Wrap})
    option->setFocusPolicy(Qt::TabFocus);
  Relax->setFocusPolicy(Qt::TabFocus);
  Previous->setFocusPolicy(Qt::TabFocus);
  Next->setFocusPolicy(Qt::TabFocus);
  Next->setDefault(true);
  // Tab moves the focus outline, not the primary action. Return on a
  // focused command is handled separately in eventFilter().
  Previous->setAutoDefault(false);
  Previous->setFlat(true);

  auto *layout = new QVBoxLayout(this);
  layout->setHorizontalSizeConstraint(QLayout::SetMinimumSize);
  // Give the query the full width. Keep its buddy on the first line
  // opposite the pane glyph and scope, even when the scope wraps.
  auto *heading = new QHBoxLayout;
  auto *label = new QLabel(this);
  label->setBuddy(Input);
  heading->addWidget(label, 0, Qt::AlignTop);
  heading->addStretch();
  heading->addWidget(ScopeIcon, 0, Qt::AlignTop);
  heading->addWidget(Scope, 0, Qt::AlignTop);
  layout->addLayout(heading);
  layout->addWidget(Input);
  // Keep each option intact, not the width of all three translations.
  auto *options = new FlowLayout;
  options->setHorizontalSpacing(2 * layout->spacing());
  options->addWidget(MatchCase);
  options->addWidget(WholeWords);
  options->addWidget(Wrap);
  layout->addLayout(options);

  // A boundary and Clear filters are mutually exclusive. Share their slot
  // so neither displaces the count or the buttons at the minimum width.
  auto *result = new QGridLayout;
  // Anchor the count by the dialog direction, not the first strong
  // character of the translation. The spare space goes between the labels.
  result->addWidget(Status, 0, 0, Qt::AlignLeading);
  result->setColumnStretch(0, 1);
  result->addWidget(Boundary, 0, 1, Qt::AlignTrailing);
  Relax->setObjectName(QStringLiteral("findInViewRelax"));
  Relax->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  auto policy = Relax->sizePolicy();
  policy.setRetainSizeWhenHidden(true);
  Relax->setSizePolicy(policy);
  result->addWidget(Relax, 0, 1, Qt::AlignTrailing);
  layout->addLayout(result);
  layout->addStretch();
  auto *buttons = new QHBoxLayout;
  auto *close = new QPushButton(this);
  close->setObjectName(QStringLiteral("findInViewClose"));
  close->setAutoDefault(false);
  buttons->addItem(leadingCommandItem(*close));
  buttons->addStretch();
  buttons->addWidget(Previous);
  buttons->addWidget(Next);
  setTabOrder(Relax, close);
  layout->addLayout(buttons);
  keepTranslated(*this, [this, label, close] {
    setWindowTitle(tr("Find in view"));
    label->setText(tr("&Text:"));
    Input->setPlaceholderText(tr("Find text"));
    MatchCase->setText(tr("Match case"));
    WholeWords->setText(tr("Whole words"));
    Wrap->setText(tr("Wrap around"));
    Relax->setText(tr("Clear filters"));
    Relax->setToolTip(
        tr("Turn off Match case and Whole words without changing the text"));
    Previous->setText(tr("Previous"));
    Next->setText(tr("Next"));
    close->setText(tr("Close"));
    Previous->setToolTip(tr("Previous match (%1 or %2)")
                             .arg(QKeySequence(Qt::SHIFT | Qt::Key_Return)
                                      .toString(QKeySequence::NativeText),
                                  QKeySequence(Qt::SHIFT | Qt::Key_F3)
                                      .toString(QKeySequence::NativeText)));
    Next->setToolTip(
        tr("Next match (%1 or %2)")
            .arg(
                QKeySequence(Qt::Key_Return).toString(QKeySequence::NativeText),
                QKeySequence(Qt::Key_F3).toString(QKeySequence::NativeText)));
    setShortcutHint(*Previous, QKeySequence(Qt::SHIFT | Qt::Key_F3));
    setShortcutHint(*Next, QKeySequence(Qt::Key_F3));
    updateScope();
    // A new language changes the wording, not the last step's outcome.
    updateStatus(Reached);
  });
  Delay.setSingleShot(true);
  Delay.setInterval(::neverd::limits::gui::kFindInViewDebounceMs);
  connect(&Delay, &QTimer::timeout, this, [this] { rebuildMatches(true); });
  connect(Input, &QLineEdit::textChanged, this, [this] {
    if (Input->text().isEmpty()) {
      rebuildMatches(false);
      return;
    }
    Pending = true;
    Delay.start();
    updateStatus();
  });
  for (auto *option : {MatchCase, WholeWords})
    connect(option, &QCheckBox::toggled, this,
            [this] { rebuildMatches(true); });
  connect(Wrap, &QCheckBox::toggled, this, [this] { updateStatus(); });
  connect(Relax, &QToolButton::clicked, this, [this] {
    // Apply both changes before selecting a result, not one match per box.
    const QSignalBlocker blockCase(MatchCase), blockWords(WholeWords);
    MatchCase->setChecked(false);
    WholeWords->setChecked(false);
    Input->setFocus();
    rebuildMatches(true);
  });
  connect(Next, &QPushButton::clicked, this, [this] { step(true); });
  connect(Previous, &QPushButton::clicked, this, [this] { step(false); });
  connect(close, &QPushButton::clicked, this, &QDialog::reject);
  for (auto *widget : findChildren<QWidget *>())
    widget->installEventFilter(this);
}

FindInViewDialog::~FindInViewDialog() { releaseTarget(); }

QSize FindInViewDialog::sizeHint() const {
  // Start with room for a long query, but let a compact pane shrink to fit.
  return WrappingDialog::sizeHint().expandedTo(
      QSize(::neverd::limits::gui_config::kMainWindowInputDialogWidth, 0));
}

QWidget *FindInViewDialog::target() const {
  return Code ? static_cast<QWidget *>(Code.data()) : Listing.data();
}

void FindInViewDialog::releaseTarget() {
  Delay.stop();
  for (const auto &connection : std::as_const(Connections))
    disconnect(connection);
  Connections.clear();
  if (auto *view = target())
    view->removeEventFilter(this);
  if (Code)
    Code->setSearchHighlight({});
  if (Listing)
    Listing->setSearchHighlight({});
  Code.clear();
  Listing.clear();
  Document.clear();
  Matches.clear();
  Ready = Pending = false;
}

void FindInViewDialog::search(CodeText *code, ListingView *listing,
                              Content content) {
  releaseTarget();
  Kind = content;
  Code = code;
  Listing = code ? nullptr : listing;
  if (!target())
    return;
  target()->installEventFilter(this);
  Connections.append(connect(target(), &QObject::destroyed, this, [this] {
    // Only the view's QObject is left by now: it has no search highlight to
    // take back, and nothing of the view is there to call.
    Code.clear();
    Listing.clear();
    reject();
  }));
  if (Code) {
    Connections.append(connect(Code, &CodeText::statusChanged, this,
                               &FindInViewDialog::refreshDocument));
    Connections.append(connect(Code, &CodeText::cursorChanged, this,
                               [this] { updateStatus(); }));
  } else {
    Connections.append(connect(Listing, &ListingView::searchDocumentChanged,
                               this, &FindInViewDialog::refreshDocument));
    Connections.append(connect(Listing, &ListingView::cursorChanged, this,
                               [this] { updateStatus(); }));
  }
  const QString seed = Code ? Code->searchSeed() : Listing->searchSeed();
  if (!seed.isEmpty())
    Input->setText(seed);
  Pending = true;
  refreshDocument();
  // Set the scope before the first show so it participates in placement.
  // When retargeting an open browser, fit the new label unless the user
  // sized the window. Qt 6.11 no longer does so on a second show().
  if (isVisible() && !testAttribute(Qt::WA_Resized)) {
    layout()->activate();
    adjustSize();
    setAttribute(Qt::WA_Resized, false);
  }
  Input->setFocus();
  Input->selectAll();
}

void FindInViewDialog::updateScope() {
  if (!target())
    return;
  const auto describe = [this](const QString &text) {
    setStatusMessage(*Scope, *ScopeIcon, text);
  };
  if (Code) {
    ScopeIcon->setIcon(icon(CodeView::iconNameOf(Code->representation())));
    describe(Kind == Content::Native
                 ? tr("%1: current function, including folded code")
                       .arg(CodeView::titleOf(Code->representation()))
                 : tr("Source: displayed text"));
    return;
  }
  ScopeIcon->setIcon(icon(Kind == Content::Bytecode
                              ? QStringLiteral("bytes")
                              : QStringLiteral("text_view")));
  switch (Kind) {
  case Content::Bytecode:
    describe(tr("Bytecode: current function, including visible PCs"));
    break;
  case Content::Web:
    describe(tr("Original source: including visible line numbers"));
    break;
  case Content::Native:
    describe(tr("Disassembly: loaded lines, including visible addresses"));
    break;
  }
}

void FindInViewDialog::refreshDocument() {
  updateScope();
  Ready = Code ? Code->complete() : Listing && Listing->searchReady();
  Document =
      Ready ? (Code ? Code->allText() : Listing->searchText()) : QString();
  // A source-only file still has a listing pane, but no instructions.
  if (Kind != Content::Native && Document.isEmpty())
    Ready = false;
  rebuildMatches(Pending);
}

void FindInViewDialog::rebuildMatches(bool select) {
  Delay.stop();
  Query = {Input->text(),
           MatchCase->isChecked() ? Qt::CaseSensitive : Qt::CaseInsensitive,
           WholeWords->isChecked()};
  Matches = Ready ? Query.matches(Document) : QVector<int>();
  if (Code)
    Code->setSearchHighlight(Query);
  if (Listing)
    Listing->setSearchHighlight(Query);
  Pending = select && !Ready;
  if (select && Ready && !Matches.isEmpty())
    step(true, false);
  else
    updateStatus();
}

std::pair<int, int> FindInViewDialog::selection() const {
  return Code      ? Code->searchSelection()
         : Listing ? Listing->searchSelection()
                   : std::pair{0, 0};
}

void FindInViewDialog::step(bool forward, bool skipSelected) {
  if (Selecting)
    return;
  const QScopedValueRollback<bool> selecting(Selecting, true);
  if (Delay.isActive()) {
    rebuildMatches(false);
    skipSelected = false;
  }
  if (!Ready || Matches.isEmpty())
    return;
  const auto [begin, end] = selection();
  auto next = std::lower_bound(Matches.cbegin(), Matches.cend(), begin);
  const bool selected = next != Matches.cend() && *next == begin &&
                        end - begin == Query.Text.size();
  int index = int(next - Matches.cbegin());
  if (forward) {
    if (skipSelected && selected)
      ++index;
  } else if (skipSelected || !selected) {
    --index;
  }
  if (index < 0 || index >= Matches.size()) {
    if (!Wrap->isChecked()) {
      updateStatus(forward ? RangeEdge::End : RangeEdge::Start);
      return;
    }
    index = forward ? 0 : int(Matches.size()) - 1;
  }
  if (Code)
    Code->selectSearchRange(Matches[index], Query.Text.size());
  else if (Listing)
    Listing->selectSearchRange(Matches[index], Query.Text.size());
  updateStatus();
}

void FindInViewDialog::updateStatus(RangeEdge edge) {
  Reached = edge;
  const bool available = Ready && !Matches.isEmpty();
  Previous->setEnabled(available);
  Next->setEnabled(available);
  const bool settled = Ready && !Delay.isActive() && !Query.Text.isEmpty();
  setStatusTone(*Status, !settled    ? QString()
                         : available ? QStringLiteral("match")
                                     : QStringLiteral("miss"));
  Relax->setVisible(settled && !available &&
                    (MatchCase->isChecked() || WholeWords->isChecked()));
  QString feedback = statusText();
  Status->setText(feedback);
  if (edge != RangeEdge::None) {
    Boundary->setText(edge == RangeEdge::End ? tr("End of search range")
                                             : tr("Start of search range"));
    feedback += QLatin1Char('\n') + Boundary->text();
  }
  Boundary->setVisible(edge != RangeEdge::None);
  Input->setAccessibleDescription(feedback);
}

QString FindInViewDialog::statusText() const {
  if (!Ready)
    return Code && Code->loading() ? tr("Waiting for source…")
                                   : tr("No searchable text available");
  if (Input->text().isEmpty())
    return tr("Enter text to find");
  if (Delay.isActive())
    return tr("Searching…");
  if (Matches.isEmpty())
    return tr("No matches");
  const auto [begin, end] = selection();
  const auto at = std::lower_bound(Matches.cbegin(), Matches.cend(), begin);
  const int current =
      at != Matches.cend() && *at == begin && end - begin == Query.Text.size()
          ? int(at - Matches.cbegin()) + 1
          : 0;
  return current ? tr("%1 of %2").arg(current).arg(Matches.size())
                 : tr("%n matches", nullptr, Matches.size());
}

bool FindInViewDialog::eventFilter(QObject *object, QEvent *event) {
  if (isVisible() && (event->type() == QEvent::ShortcutOverride ||
                      event->type() == QEvent::KeyPress)) {
    auto *key = static_cast<QKeyEvent *>(event);
    const auto mods = key->modifiers() & ~Qt::KeypadModifier;
    const bool dialog = object != target();
    const bool find = dialog && key->matches(QKeySequence::Find);
    const bool next = key->key() == Qt::Key_F3 && !(mods & ~Qt::ShiftModifier);
    const bool arrow = object == Input && mods == Qt::NoModifier &&
                       (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down);
    const bool enter =
        dialog &&
        (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
        !(mods & ~Qt::ShiftModifier);
    const bool escape = key->key() == Qt::Key_Escape && mods == Qt::NoModifier;
    if (find || next || arrow || enter || escape) {
      event->accept();
      if (event->type() == QEvent::KeyPress) {
        if (escape)
          reject();
        else if (find) {
          Input->setFocus();
          Input->selectAll();
        } else if (enter && mods == Qt::NoModifier &&
                   (object == Relax || qobject_cast<QPushButton *>(object))) {
          static_cast<QAbstractButton *>(object)->click();
        } else
          step(arrow ? key->key() == Qt::Key_Down
                     : !(mods & Qt::ShiftModifier));
      }
      return true;
    }
  }
  return WrappingDialog::eventFilter(object, event);
}

void FindInViewDialog::done(int result) {
  const QPointer<QWidget> view = target();
  const bool returnFocus = isActiveWindow();
  releaseTarget();
  WrappingDialog::done(result);
  if (returnFocus && view && view->isVisible()) {
    // A modeless search may belong to a floating reader. setFocus alone
    // only records which widget should receive input on future activation.
    view->window()->activateWindow();
    view->setFocus();
  }
}

} // namespace neverd::gui
