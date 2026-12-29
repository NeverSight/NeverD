//===- BytecodeView.cpp - Workbench VM documents --------------------------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reuse the workbench's navigable, searchable source and listing surfaces.
/// The index in the Functions pane shares a model with the source selector.
//===----------------------------------------------------------------------===//

#include "BytecodeView.h"

#include "../ResourceLimits.h"
#include "BidiText.h"
#include "BytecodeReader.h"
#include "ChooserView.h"
#include "CodeView.h"
#include "CommandInput.h"
#include "DisassemblyView.h"
#include "ElidedLabel.h"
#include "EmptyState.h"
#include "IconLabel.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "JumpDialog.h"
#include "KeepTranslated.h"
#include "ListingView.h"
#include "ModelessDialog.h"
#include "ProjectDatabase.h"
#include "Session.h"
#include "ShrinkableRow.h"
#include "SingleLineText.h"
#include "WorkbenchStyle.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPromise>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QStackedLayout>
#include <QStandardItemModel>
#include <QStyle>
#include <QTextDocument>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>
#include <memory>
#include <utility>

namespace neverd::gui {
namespace {
class DocumentJump final : public QInputDialog {
public:
  using QInputDialog::QInputDialog;

  void done(int result) override {
    // By the time rejected() is emitted, the dialog is already hidden.
    // Restore the reader's own window only for an active cancellation.
    // Accepting instead raises the destination, which may be floating.
    const QPointer<QWidget> reader =
        result == Rejected && isActiveWindow() ? parentWidget() : nullptr;
    QInputDialog::done(result);
    if (reader && reader->isVisible())
      reader->window()->activateWindow();
  }
};

QToolButton *command(QWidget *parent, const QString &name) {
  auto *button = makeRowTool(parent, icon(name));
  button->setIconSize(QSize(16, 16));
  // Leave the caret in the document on a mouse click.
  button->setFocusPolicy(Qt::TabFocus);
  button->setCursor(Qt::PointingHandCursor);
  return button;
}

void describe(QToolButton *button, const QString &text) {
  button->setToolTip(text);
  button->setAccessibleName(text);
}

void prepareSelector(QComboBox *box, const QString &name) {
  box->setObjectName(name);
  box->setFrame(false);
  box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  box->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
}

// One instruction can contribute to more than one statement. Keep a
// still-matching selection instead of jumping to the first line or PC.
bool mapsTo(const QJsonObject &instruction, int line) {
  if (instruction["source_line"].toInt() == line)
    return true;
  for (const auto &entry : instruction["source_spans"].toArray()) {
    const auto span = entry.toObject();
    const int start = span["line"].toInt();
    if (start <= line && line <= span["end_line"].toInt(start))
      return true;
  }
  return false;
}

int functionIndex(const QJsonArray &rows, int id) {
  for (int i = 0; i < rows.size(); ++i)
    if (rows.at(i).toObject()["id"].toInt(-1) == id)
      return i;
  return -1;
}

QHBoxLayout *headerLayout(QWidget *header) {
  auto *row = new QHBoxLayout(header);
  row->setContentsMargins(6, 3, 6, 3);
  row->setSpacing(4);
  makeRowShrinkable(*header);
  return row;
}

} // namespace

BytecodeView::BytecodeView(Session &session, ChooserView &functions,
                           DisassemblyView &assembly, CodeView &code)
    : QWidget(&functions), session_(session), functions_(functions),
      listing_(*assembly.listing()), code_(code) {
  setObjectName(QStringLiteral("bytecodeFunctions"));
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  auto *filterBar = new QWidget(this);
  auto *search = headerLayout(filterBar);
  filter_ = makeFilterEdit(filterBar);
  filter_->setObjectName(QStringLiteral("bytecodeFilter"));
  search->addWidget(filter_);
  layout->addWidget(filterBar);
  model_ = new QStandardItemModel(this);
  proxy_ = new QSortFilterProxyModel(this);
  proxy_->setSourceModel(model_);
  proxy_->setFilterCaseSensitivity(Qt::CaseInsensitive);
  tree_ = new QTreeView(this);
  tree_->setObjectName(QStringLiteral("bytecodeList"));
  tree_->setRootIsDecorated(false);
  tree_->setHeaderHidden(true);
  tree_->setFrameShape(QFrame::NoFrame);
  tree_->setUniformRowHeights(true);
  tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  tree_->setSelectionMode(QAbstractItemView::SingleSelection);
  tree_->setTextElideMode(Qt::ElideMiddle);
  tree_->setIconSize(QSize(16, 16));
  tree_->setModel(proxy_);
  tree_->setMouseTracking(true);
  layout->addWidget(tree_, 1);
  empty_ = emptyStateLabel(*tree_, {}, icon("search_text"));
  count_ = new QLabel(this);
  makeStatusLine(*count_);
  count_->setTextFormat(Qt::PlainText);
  layout->addWidget(count_);
  setFocusProxy(tree_);

  // Keep the member picker with the listing, not in a dock the reader
  // might close while comparing the two documents.
  listingBar_ = new QWidget(&assembly);
  auto *instructions = headerLayout(listingBar_);
  component_ = new QComboBox(listingBar_);
  prepareSelector(component_, QStringLiteral("bytecodeComponent"));
  // Both states reserve the combo's natural height, so the first rows in
  // the two documents line up even when only a file name is needed.
  members_ = new QStackedLayout();
  instructions->addLayout(members_, 1);
  members_->addWidget(component_);
  auto *singleMember = new QWidget(listingBar_);
  auto *name = new QHBoxLayout(singleMember);
  name->setContentsMargins(0, 0, 0, 0);
  name->setSpacing(6);
  name->addWidget(new IconLabel(icon("file"), singleMember));
  memberName_ = new ElidedLabel(singleMember);
  name->addWidget(memberName_, 1);
  members_->addWidget(singleMember);
  instructionCount_ = new QLabel(listingBar_);
  instructionCount_->setProperty("statusLine", true);
  instructionCount_->setMinimumWidth(0);
  instructions->addWidget(instructionCount_);
  copyListing_ = command(listingBar_, QStringLiteral("copy_text"));
  copyListing_->setObjectName(QStringLiteral("bytecodeCopyListing"));
  instructions->addWidget(copyListing_);
  assembly.addDocumentBar(listingBar_);

  bar_ = new QWidget(&code);
  auto *bar = headerLayout(bar_);
  method_ = new QComboBox(bar_);
  prepareSelector(method_, QStringLiteral("bytecodeMethod"));
  method_->setModel(model_);
  bar->addWidget(method_, 1);
  copy_ = command(bar_, QStringLiteral("copy_text"));
  copy_->setObjectName(QStringLiteral("bytecodeCopySource"));
  save_ = command(bar_, QStringLiteral("save_text"));
  save_->setObjectName(QStringLiteral("bytecodeSaveSource"));
  bar->addWidget(copy_);
  bar->addWidget(save_);
  noSource_ = emptyStateLabel(*code.text(), {}, icon("pseudocode"));
  noInstructions_ = emptyStateLabel(listing_, {}, icon("bytes"));
  retranslate();
  copyFeedback_.setSingleShot(true);
  connect(&copyFeedback_, &QTimer::timeout, this, &BytecodeView::resetCopy);
  connect(copyListing_, &QToolButton::clicked, this, [this] {
    copyText(copyListing_, webDocument() ? original_ : listing_.searchText());
  });
  connect(&session_, &Session::stateChanged, this,
          &BytecodeView::readMemberWhenReady);
  connect(&session_, &Session::readsCancelled, this, [this] {
    if (memberRead_ != MemberRead::Idle)
      componentFailed(tr("Cancelled"));
  });

  connect(copy_, &QToolButton::clicked, this,
          [this] { copyText(copy_, source_); });
  connect(save_, &QToolButton::clicked, this, &BytecodeView::saveSource);
  connect(component_, &QComboBox::currentIndexChanged, this,
          &BytecodeView::selectComponent);
  connect(method_, &QComboBox::currentIndexChanged, this, [this](int index) {
    const auto from = place();
    showFunction(index);
    if (!following_)
      remember(from);
  });
  // An explicit choice in this member takes precedence over a pending
  // history or citation jump. A manually selected member, on the other
  // hand, is exactly the one whose functions the user is filtering.
  const auto keepMember = [this] {
    if (memberRead_ == MemberRead::Idle && session_.queries().hasPending())
      session_.queries().unsubscribeOwner(this);
  };
  connect(filter_, &QLineEdit::textEdited, this, keepMember);
  const auto choose = [this, keepMember](const QModelIndex &current) {
    if (current.isValid()) {
      keepMember();
      method_->setCurrentIndex(proxy_->mapToSource(current).row());
    }
  };
  // While typing, the arrows browse candidates, not history. Return commits
  // the chosen row. In the list itself a selection opens the body directly.
  navigateFromFilter(*filter_, *tree_);
  connect(tree_->selectionModel(), &QItemSelectionModel::currentChanged, this,
          [this, choose, keepMember](const QModelIndex &current) {
            if (filter_->hasFocus())
              keepMember();
            else
              choose(current);
          });
  connect(tree_, &QTreeView::clicked, this, choose);
  connect(filter_, &QLineEdit::textChanged, this, [this](const QString &text) {
    const QSignalBlocker block(tree_->selectionModel());
    proxy_->setFilterFixedString(text.trimmed());
    selectRow();
  });
  activateOnReturn(*tree_);
  const auto jump = [this, choose](const QModelIndex &index) {
    choose(index);
    emit paneRequested(place().left);
  };
  connect(tree_, &QTreeView::activated, this, jump);
  connect(filter_, &QLineEdit::returnPressed, this, [this, jump] {
    if (!proxy_->rowCount())
      return;
    const auto current = tree_->currentIndex();
    jump(current.isValid() ? current : proxy_->index(0, 0));
  });
  auto *escape = new QShortcut(QKeySequence(Qt::Key_Escape), filter_);
  escape->setContext(Qt::WidgetShortcut);
  connect(escape, &QShortcut::activated, this, [this] {
    if (filter_->text().isEmpty())
      emit paneRequested(place().left);
    else
      filter_->clear();
  });
  connect(qApp, &QApplication::focusChanged, this,
          [this, keepMember](QWidget *previous, QWidget *current) {
            if (!active() || !current)
              return;
            if (current == filter_)
              keepMember();
            if (previous == filter_ && current != tree_)
              selectRow();
            const bool left =
                current == &listing_ || listing_.isAncestorOf(current);
            if (!left && current != code_.text() &&
                !code_.isAncestorOf(current))
              return; // Keep the last pane while filtering or using a menu.
            if (listingActive_ != left) {
              listingActive_ = left;
              emit positionChanged();
            }
          });
  connect(&listing_, &ListingView::cursorChanged, this,
          &BytecodeView::followInstruction);
  connect(code.text(), &CodeText::cursorChanged, this,
          &BytecodeView::followSource);
}

void BytecodeView::copyText(QToolButton *button, const QString &text) {
  resetCopy();
  QApplication::clipboard()->setText(text);
  copied_ = button;
  copied_->setIcon(icon(QStringLiteral("copied")));
  copied_->setToolTip(tr("Copied"));
  copied_->setAccessibleDescription(copied_->toolTip());
  copyFeedback_.start(1500);
}

void BytecodeView::resetCopy() {
  if (!copied_)
    return;
  copyFeedback_.stop();
  copied_->setIcon(icon(QStringLiteral("copy_text")));
  copied_->setToolTip(copied_->accessibleName());
  copied_->setAccessibleDescription({});
  copied_ = nullptr;
}

QString BytecodeView::anonymousName(int id) const {
  return id == currentRoot_ ? tr("Main chunk") : tr("Prototype %1").arg(id);
}

void BytecodeView::retranslate() {
  resetCopy();
  filter_->setPlaceholderText(tr("Filter functions"));
  empty_->setText(tr("No matching functions"));
  component_->setAccessibleName(tr("Component"));
  method_->setAccessibleName(tr("Function"));
  memberName_->setAlignment(Qt::AlignVCenter | Qt::AlignAbsolute |
                            (isRightToLeft() ? Qt::AlignRight : Qt::AlignLeft));
  describe(copyListing_,
           webDocument() ? tr("Copy original source") : tr("Copy disassembly"));
  describe(copy_, tr("Copy source"));
  describe(save_, tr("Save source as…"));
  if (!active())
    return;
  // The translated names of anonymous prototypes participate in filtering.
  // Update them in place, without clearing the filter or reopening the body.
  const QSignalBlocker block(method_);
  const QSignalBlocker selection(tree_->selectionModel());
  for (int i = 0; i < model_->rowCount(); ++i) {
    const auto function = methods_.at(i).toObject();
    if (function["name"].toString().isEmpty() &&
        function["status"] != "extracted_source") {
      const auto title = anonymousName(function["id"].toInt());
      model_->item(i)->setText(title);
      model_->item(i)->setToolTip(Qt::convertFromPlainText(title));
    }
  }
  selectRow();
  updateFunctionLabels();
}

void BytecodeView::closeDocument() {
  if (!active())
    return;
  resetCopy();
  path_.clear();
  memberRead_ = MemberRead::Idle;
  listingBar_->hide();
  session_.queries().unsubscribeOwner(this);
  functions_.setDocumentList(nullptr);
  code_.setDocumentBar(nullptr);
  noSource_->hide();
  noInstructions_->hide();
  code_.text()->clear();
  listing_.clear();
  components_.clear();
  initialMembers_.clear();
  methods_ = {};
  displayedMethod_ = -1;
  back_.clear();
  forward_.clear();
  firstInstruction_.clear();
  source_.clear();
  original_.clear();
  language_.clear();
  const QSignalBlocker block(method_);
  model_->clear();
}

void BytecodeView::showDocument(const QString &path,
                                const QJsonObject &report) {
  // Selection signals while rebuilding the docks must not expose the new
  // document under the previous plugin owner's identity.
  const QScopedValueRollback opening(opening_, true);
  closeDocument();
  path_ = path;
  language_ = report["language"].toString();
  document_ = report["document"].toString();
  listingActive_ = false;
  digest_ = report["input_sha256"].toString();
  dialect_ = report["evidence"].toObject()["dialect"].toString(language_);
  const auto rows = report["functions"].toArray();
  initialRoot_ = report["root"].toInt(-1);
  if (webDocument())
    original_ = rows.first().toObject()["source"].toString();
  describe(copyListing_,
           webDocument() ? tr("Copy original source") : tr("Copy disassembly"));
  int initial = rows.first().toObject()["component"].toInt(-1);
  for (const auto &row : rows) {
    const auto function = row.toObject();
    const int id = function["component"].toInt(-1);
    initialMembers_[id].append(row);
    if (function["id"].toInt() == initialRoot_)
      initial = id;
  }
  const QSignalBlocker block(component_);
  component_->clear();
  for (const auto &value : report["components"].toArray()) {
    const auto item = value.toObject();
    const int id = item["id"].toInt();
    const auto error = BytecodeReader::diagnostic(item);
    if (!error.isEmpty())
      emit notice(QStringLiteral("%1: %2").arg(item["name"].toString(), error),
                  1);
    if (!initialMembers_.contains(id) && !BytecodeReader::selectable(item))
      continue;
    components_.insert(id, item);
    const auto title = singleLineDisplayText(item["name"].toString());
    component_->addItem(icon(item["kind"] == "source" ? "pseudocode" : "file"),
                        title, id);
    component_->setItemData(component_->count() - 1,
                            Qt::convertFromPlainText(title), Qt::ToolTipRole);
  }
  if (component_->count() == 0)
    component_->addItem(QFileInfo(path).fileName(), initial);
  component_->setCurrentIndex(component_->findData(initial));
  members_->setCurrentIndex(component_->count() > 1 ? 0 : 1);
  memberName_->setFullText(component_->currentText());
  memberName_->setToolTip(Qt::convertFromPlainText(leftToRight(path_)));
  listingBar_->show();
  functions_.setDocumentList(this);
  code_.setDocumentBar(bar_);
  selectComponent();
  // The root initializes the original listing. Keep that pane intact and
  // start the source pane on the first parser-proven section, if any.
  if (webDocument() && method_->count() > 1)
    method_->setCurrentIndex(1);
}

QString BytecodeView::selectedFunction() const {
  return tree_->currentIndex().data().toString();
}

QJsonObject BytecodeView::identity() const {
  if (opening_ || !active() || digest_.isEmpty() || document_.isEmpty())
    return {};
  return {{"document", document_}, {"sha256", digest_}};
}

QJsonObject BytecodeView::context() const {
  auto result = identity();
  if (result.isEmpty())
    return {};
  result["input_path"] = path_;
  const int i = method_->currentIndex();
  if (i < 0)
    return result;
  const bool listing = usesListing();
  const bool wholeFile = listing && webDocument();
  const auto body = methods_.at(wholeFile ? 0 : i).toObject();
  const bool instructions = listing && !webDocument();
  QJsonObject position{{"function", body["id"]},
                       {"name", wholeFile ? QFileInfo(path_).fileName()
                                          : method_->currentText()}};
  if (body["component"].isDouble()) {
    position["component"] = body["component"];
    position["component_name"] = component_->currentText();
  }
  if (instructions) {
    if (const auto *line = listing_.cursorLine()) {
      position["view"] = "instructions";
      position["offset"] = listing_.bytecodeRow();
      position["pc"] = line->row.value("pc");
    }
  } else if (body["source"].isString()) {
    position["view"] = "source";
    const auto offset =
        wholeFile ? listing_.bytecodeRow() : code_.text()->cursorLine();
    position["offset"] = offset;
    if (webDocument()) {
      if (body["id"].toInt() != currentRoot_)
        position["name"] = body["name"];
      position["original_line"] = body["original_line"].toInt() + offset;
    }
  }
  result["document_selection"] = position;
  const auto selection =
      listing ? listing_.selectedText() : code_.text()->selectedText();
  if (!selection.isEmpty())
    result["selection_text"] =
        selection.left(::neverd::limits::gui::plugin::kMaxSelectionCharacters);
  return result;
}

QFuture<bool> BytecodeView::locate(const QJsonObject &position) {
  if (identity().isEmpty() || memberRead_ != MemberRead::Idle ||
      position["document"] != document_ || position.contains("address") ||
      (position["view"] != "source" && position["view"] != "instructions") ||
      position["function"].toInt(-1) < 0 || position["offset"].toInt(-1) < 0 ||
      (position.contains("component") && position["component"].toInt(-1) < 0))
    return QtFuture::makeReadyValueFuture(false);
  const int member = component_->findData(position["component"].toInt(-1));
  if (member < 0)
    return QtFuture::makeReadyValueFuture(false);
  return visitMember(
      member, [this, position, member](const QJsonArray &rows, int root) {
        return reveal(position, member, rows, root);
      });
}

QFuture<bool>
BytecodeView::visitMember(int member,
                          std::function<bool(const QJsonArray &, int)> visit) {
  // A new, even immediately resolvable, destination supersedes a pending one.
  session_.queries().unsubscribeOwner(this);
  if (member == component_->currentIndex())
    return QtFuture::makeReadyValueFuture(visit(methods_, currentRoot_));
  const int id = component_->itemData(member).toInt();
  if (initialMembers_.contains(id))
    return QtFuture::makeReadyValueFuture(
        visit(initialMembers_.value(id), initialRoot_));

  // Don't change the visible member until its digest and the requested row
  // have been verified. A later member choice or close cancels this read.
  const auto kind =
      language_ == "Java" ? BytecodeKind::Java : BytecodeKind::Python;
  const auto version = code_.text()->documentVersion();
  auto pending = std::make_shared<QPromise<bool>>();
  pending->start();
  // An unsubscribed query drops its callback, canceling the promise.
  auto outcome = pending->future().onCanceled([] { return false; });
  BytecodeReader{path_, kind, id, digest_}.read(
      session_.queries(), this,
      [this, pending, version, id, visit = std::move(visit)](
          const QJsonObject &report, const QString &error) {
        if (!active() || code_.text()->documentVersion() != version ||
            session_.opening())
          return;
        bool shown = false;
        if (error.isEmpty()) {
          updateComponent(id, report);
          shown =
              visit(report["functions"].toArray(), report["root"].toInt(-1));
        }
        if (!shown)
          emit notice(
              error.isEmpty() ? tr("No readable code was found.") : error, 1);
        pending->addResult(shown);
        pending->finish();
      });
  return outcome;
}

bool BytecodeView::reveal(const QJsonObject &position, int member,
                          const QJsonArray &rows, int root) {
  const int offset = position["offset"].toInt();
  const bool source = position["view"] == "source";
  const int index = functionIndex(rows, position["function"].toInt());
  if (index < 0)
    return false;
  const auto function = rows.at(index).toObject();
  if (source) {
    const auto text = function["source"].toString();
    if (text.isEmpty())
      return false;
    auto lines = text;
    lines.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    lines.replace(u'\r', u'\n');
    if (webDocument())
      lines.replace(QChar::LineSeparator, u'\n')
          .replace(QChar::ParagraphSeparator, u'\n');
    if (offset >= lines.count(u'\n') + int(!lines.endsWith(u'\n')))
      return false;
  } else if (offset >= function["instructions"].toArray().size()) {
    return false;
  }
  const auto from = place();
  selectDestination(member, rows, root, index);
  jumpTo(!source, offset);
  remember(from);
  return true;
}

void BytecodeView::selectDestination(int member, const QJsonArray &rows,
                                     int root, int index) {
  // Neither a verified link nor history should visit a temporary root
  // function before arriving at the requested body.
  const QScopedValueRollback silent(following_, true);
  if (member != component_->currentIndex()) {
    const QSignalBlocker guard(component_);
    filter_->clear();
    component_->setCurrentIndex(member);
    component_->setToolTip(Qt::convertFromPlainText(component_->currentText()));
    showFunctions(rows, root, index);
  } else {
    if (!proxy_->mapFromSource(model_->index(index, 0)).isValid())
      filter_->clear();
    method_->setCurrentIndex(index);
  }
}

void BytecodeView::jumpTo(bool listing, int offset) {
  emit paneRequested(listing);
  if (listing) {
    listing_.setBytecodeCursor(offset, 0);
  } else {
    code_.text()->setCursorLine(offset);
  }
}

// Changing a function or archive member can leave the last focused pane
// empty. Use the same surviving pane for navigation and the chat selection.
bool BytecodeView::usesListing() const {
  return listing_.cursorLine() &&
         (listingActive_ || !code_.text()->lineCount());
}

BytecodeView::Place BytecodeView::place() const {
  if (displayedMethod_ < 0)
    return {-1, -1, {}, {}, false, {}, 0};
  // A combo box already has its *new* index in currentIndexChanged.
  // Read the IDs and caption of the body still on screen.
  const auto body = methods_.at(displayedMethod_).toObject();
  auto *code = code_.text();
  const int line = code->lineCount() ? code->cursorLine() : -1;
  const int row = listing_.cursorLine() ? listing_.bytecodeRow() : -1;
  const bool left = usesListing();
  const auto number =
      left
          ? (webDocument() ? row + 1
                           : listing_.cursorLine()->row.value("pc").toInteger())
          : line + 1 + (webDocument() ? sectionStart_ : 0);
  return {
      body["component"].toInt(-1),
      body["id"].toInt(),
      {line, code->cursorColumn(), code->verticalScrollBar()->value()},
      {row, listing_.bytecodeColumn(), listing_.verticalScrollBar()->value()},
      left,
      method_->itemText(left && webDocument() ? 0 : displayedMethod_),
      number};
}

bool BytecodeView::canJump() const {
  return displayedMethod_ >= 0 &&
         (code_.text()->lineCount() || listing_.cursorLine());
}

void BytecodeView::jumpAnywhere(QWidget *owner) {
  if (!canJump())
    return;
  const auto here = place();
  const bool listing = here.left;
  const bool pc = listing && !webDocument();
  const int first = webDocument() && !listing ? sectionStart_ + 1 : 1;
  const int count =
      listing ? listing_.bytecodeRowCount() : code_.text()->lineCount();
  const auto version = code_.text()->documentVersion();
  auto *dialog = new DocumentJump(owner);
  dialog->setObjectName(QStringLiteral("documentJump"));
  dialog->setWindowIcon(icon(QStringLiteral("jump")));
  dialog->setTextValue(pc ? listing_.cursorLine()->prefix
                          : QString::number(first + (listing ? here.listing.row
                                                             : here.code.row)));
  auto *field = dialog->findChild<QLineEdit *>();
  field->setObjectName(QStringLiteral("commandInputField"));
  field->setClearButtonEnabled(true);
  field->setLayoutDirection(Qt::LeftToRight);
  dialog->setOkButtonText(JumpDialog::tr("Jump"));
  auto *jump =
      dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
  const auto caption = [pc, listing] {
    return pc        ? tr("Instruction PC:")
           : listing ? tr("Original line:")
                     : tr("Source line:");
  };
  auto *heading = inputHeading(*dialog, caption(),
                               pc        ? QStringLiteral("text_view")
                               : listing ? QStringLiteral("file")
                                         : QStringLiteral("pseudocode"));
  auto *hint = new ElidedLabel(dialog);
  hint->setProperty("statusLine", true);
  if (heading)
    heading->addWidget(hint, 1);
  else
    hint->hide();

  // Resolve against the displayed rows, not the length of the original
  // string, a debug line table or a native address expression.
  const auto destination = [this, field, first, count, pc] {
    const auto text = field->text().trimmed();
    bool valid = false;
    const auto value = text.toLongLong(&valid, 10);
    if (!valid || !text.front().isDigit())
      return -1;
    if (pc)
      return listing_.bytecodeRowForPC(value);
    return value >= first && value - first < count ? int(value - first) : -1;
  };
  const auto update = [this, field, jump, hint, destination, pc, first, count] {
    const int row = destination();
    jump->setEnabled(row >= 0);
    const bool error = row < 0 && !field->text().trimmed().isEmpty();
    QString message;
    if (!pc) {
      const auto start = QString::number(first);
      const auto end = QString::number(first + count - 1);
      message = error ? tr("Enter a line from %1 to %2")
                            .arg(leftToRight(start), leftToRight(end))
                      : leftToRight(start + u'–' + end);
    } else if (error)
      message = tr("No instruction at this PC");
    else if (row >= 0)
      message = leftToRight(methods_.at(displayedMethod_)
                                .toObject()["instructions"]
                                .toArray()
                                .at(row)
                                .toObject()["opcode"]
                                .toString());
    hint->setFullText(message);
    setStatusTone(*hint, error ? QStringLiteral("error") : QString());
    field->setAccessibleDescription(message);
  };
  keepTranslated(*dialog, [dialog, field, hint, caption, update] {
    dialog->setWindowTitle(JumpDialog::tr("Jump"));
    dialog->setOkButtonText(JumpDialog::tr("Jump"));
    dialog->setLabelText(caption());
    field->setAccessibleName(caption());
    hint->setAlignment(QStyle::visualAlignment(
        dialog->layoutDirection(), Qt::AlignTrailing | Qt::AlignVCenter));
    update();
  });
  connect(field, &QLineEdit::textChanged, dialog, update);
  connect(
      code_.text(), &CodeText::statusChanged, dialog, [this, dialog, version] {
        if (dialog->isVisible() && code_.text()->documentVersion() != version)
          dialog->reject();
      });
  connect(dialog, &QDialog::accepted, this,
          [this, version, listing, destination] {
            if (!active() || session_.opening() ||
                code_.text()->documentVersion() != version)
              return;
            const int offset = destination();
            if (offset < 0)
              return;
            // A pending evidence jump to another member must not overtake
            // this newer local jump, even within the same displayed body.
            session_.queries().unsubscribeOwner(this);
            const auto from = place();
            jumpTo(listing, offset);
            remember(from);
          });
  field->setFocus();
  field->selectAll();
  showModelessDialog(dialog, owner, &session_);
}

void BytecodeView::remember(Place from) {
  if (opening_ || from.function < 0)
    return;
  const auto to = place();
  if (from.component == to.component && from.function == to.function &&
      from.left == to.left && from.code.row == to.code.row &&
      from.listing.row == to.listing.row)
    return;
  forward_.clear();
  if (back_.size() == ::neverd::limits::gui::kDisassemblyViewMaxHistory)
    back_.erase(back_.begin());
  back_.push_back(std::move(from));
  emit historyChanged();
}

void BytecodeView::navigateHistory(bool forward, std::size_t steps) {
  const auto &places = forward ? forward_ : back_;
  if (memberRead_ != MemberRead::Idle || !steps || steps > places.size())
    return;
  const auto &stop = places[places.size() - steps];
  const int member = component_->findData(stop.component);
  if (member < 0)
    return;
  visitMember(member, [this, member, forward, steps](const QJsonArray &rows,
                                                     int root) {
    auto &past = forward ? forward_ : back_;
    auto &future = forward ? back_ : forward_;
    // The original digest and member must match before moving either
    // stack. A failed read leaves the current document and retry intact.
    const int index = functionIndex(rows, past[past.size() - steps].function);
    if (index < 0)
      return false;
    auto target = place();
    for (auto n = steps; n > 0; --n) {
      if (target.function >= 0)
        future.push_back(std::move(target));
      target = std::move(past.back());
      past.pop_back();
    }
    selectDestination(member, rows, root, index);
    {
      // Neither cursor is a substitute for the other when synchronization
      // was disabled or one side had no mapping.
      const QScopedValueRollback guard(following_, true);
      if (target.code.row >= 0) {
        code_.text()->verticalScrollBar()->setValue(target.code.top);
        code_.text()->setCursorLine(target.code.row, target.code.column);
      }
      if (target.listing.row >= 0) {
        listing_.verticalScrollBar()->setValue(target.listing.top);
        listing_.setBytecodeCursor(target.listing.row, target.listing.column);
      }
    }
    emit paneRequested(target.left);
    emit positionChanged();
    emit historyChanged();
    return true;
  });
}

QStringList BytecodeView::stops(bool forward) const {
  const auto &places = forward ? forward_ : back_;
  QStringList result;
  for (auto it = places.crbegin(); it != places.crend(); ++it) {
    auto text = it->name;
    if (component_->count() > 1) {
      const auto member = singleLineDisplayText(
          components_.value(it->component)["name"].toString());
      if (!member.isEmpty() && member != text)
        text.prepend(member + QStringLiteral(" · "));
    }
    if (it->left && !webDocument())
      text += QStringLiteral(" · PC %1").arg(it->number);
    else if (it->left || it->code.row >= 0)
      text += QStringLiteral(":%1").arg(it->number);
    result.append(leftToRight(text));
    if (result.size() == ::neverd::limits::gui::kMainWindowHistoryListStops)
      break;
  }
  return result;
}

void BytecodeView::focusFilter() {
  window()->activateWindow();
  filter_->setFocus(Qt::ShortcutFocusReason);
  filter_->selectAll();
}

void BytecodeView::stepFunction(bool forward) {
  const auto row = tree_->currentIndex().row();
  const auto next =
      forward ? row + 1 : (row < 0 ? proxy_->rowCount() : row) - 1;
  if (const auto index = proxy_->index(next, 0); index.isValid())
    method_->setCurrentIndex(proxy_->mapToSource(index).row());
}

QString BytecodeView::listingTitle() const {
  const auto title =
      webDocument()
          ? tr("Original source")
          : QCoreApplication::translate("neverd::gui::MainWindow", "Bytecode");
  return title + QStringLiteral(" · ") + dialect();
}

QString BytecodeView::dialect() const {
  const auto component = components_.value(component_->currentData().toInt());
  const int release = component["inventory"].toObject()["java_release"].toInt();
  if (release > 0)
    return QStringLiteral("Java %1").arg(release);
  return component["dialect"].toString(dialect_);
}

void BytecodeView::selectComponent() {
  const auto from = place();
  session_.queries().unsubscribeOwner(this);
  const int id = component_->currentData().toInt();
  component_->setToolTip(Qt::convertFromPlainText(component_->currentText()));
  // Retain the opening report and just the selected member, not every
  // report the reader visits in a large archive.
  memberRead_ =
      initialMembers_.contains(id) ? MemberRead::Idle : MemberRead::Waiting;
  // Clear the old filter once, not again when this member's rows arrive.
  filter_->clear();
  showFunctions(initialMembers_.value(id), initialRoot_);
  remember(from);
  readMemberWhenReady();
}

void BytecodeView::updateComponent(int id, const QJsonObject &report) {
  for (const auto &entry : report["components"].toArray()) {
    const auto component = entry.toObject();
    if (component["id"].toInt() == id) {
      components_[id] = component;
      break;
    }
  }
}

void BytecodeView::readMemberWhenReady() {
  // Closing a native image restarts its worker. A reader can pick another
  // member before the replacement says hello. Only read the last selection.
  if (memberRead_ != MemberRead::Waiting || session_.starting())
    return;
  memberRead_ = MemberRead::Reading;
  const int id = component_->currentData().toInt();
  const auto kind =
      language_ == "Java" ? BytecodeKind::Java : BytecodeKind::Python;
  BytecodeReader{path_, kind, id, digest_}.read(
      session_.queries(), this,
      [this, id](const QJsonObject &report, const QString &error) {
        if (!error.isEmpty()) {
          componentFailed(error);
          return;
        }
        memberRead_ = MemberRead::Idle;
        updateComponent(id, report);
        showFunctions(report["functions"].toArray(), report["root"].toInt(-1));
      });
}

void BytecodeView::componentFailed(const QString &reason) {
  memberRead_ = MemberRead::Idle;
  noSource_->setText(reason);
  updateFunctionLabels();
  emit historyChanged();
  emit notice(reason, 1);
}

void BytecodeView::showFunctions(const QJsonArray &rows, int rootId,
                                 int index) {
  methods_ = rows;
  currentRoot_ = rootId;
  const QSignalBlocker block(method_);
  const QSignalBlocker selection(tree_->selectionModel());
  model_->clear();
  int current = index >= 0 ? index : 0;
  for (const auto &entry : rows) {
    const auto function = entry.toObject();
    const auto itemId = function["id"].toInt();
    const bool root = currentRoot_ == itemId;
    if (root && index < 0)
      current = model_->rowCount();
    auto title = function["name"].toString();
    if (function["status"] == "extracted_source" && (!webDocument() || root))
      title = component_->currentText();
    else if (webDocument())
      title += QStringLiteral(" · L%1").arg(function["original_line"].toInt());
    else if (title.isEmpty())
      title = anonymousName(itemId);
    else
      title += function["descriptor"].toString();
    title = singleLineDisplayText(title);
    auto *item =
        new QStandardItem(rowIcon(root ? "pseudocode" : "functions"), title);
    item->setToolTip(Qt::convertFromPlainText(title));
    model_->appendRow(item);
  }
  method_->setCurrentIndex(model_->rowCount() ? current : -1);
  showFunction(method_->currentIndex());
}

void BytecodeView::selectRow() {
  const QSignalBlocker selection(tree_->selectionModel());
  const auto index =
      proxy_->mapFromSource(model_->index(method_->currentIndex(), 0));
  tree_->setCurrentIndex(index);
  if (index.isValid())
    tree_->scrollTo(index);
  count_->setText(
      tr("%1 of %2").arg(proxy_->rowCount()).arg(model_->rowCount()));
  empty_->setVisible(!proxy_->rowCount() && model_->rowCount());
}

void BytecodeView::showFunction(int index) {
  if (!active())
    return;
  displayedMethod_ = index;
  resetCopy();
  const QScopedValueRollback guard(following_, true);
  selectRow();
  const auto function =
      index < 0 ? QJsonObject() : methods_.at(index).toObject();
  const auto instructions = function["instructions"].toArray();
  source_ = function["source"].toString();
  firstInstruction_.clear();
  // Line numbers in a recovery report start at one. Only map lines named by
  // the reader; source-file line tables are not a reconstruction map.
  for (int i = int(instructions.size()) - 1; i >= 0; --i) {
    const auto row = instructions.at(i).toObject();
    if (const auto line = row["source_line"].toInt(); line > 0)
      firstInstruction_[line - 1] = i;
    for (const auto &span : row["source_spans"].toArray()) {
      const auto range = span.toObject();
      const int start = range["line"].toInt();
      const int end = range["end_line"].toInt(start);
      for (int line = start; line > 0 && line <= end; ++line)
        firstInstruction_[line - 1] = i;
    }
  }

  if (webDocument()) {
    // The parser returns exact, non-overlapping ranges of the original.
    // Only these ranges may synchronize the two independent selections.
    sectionStart_ = function["original_line"].toInt(1) - 1;
    auto display = source_;
    display.replace(QChar::LineSeparator, u'\n')
        .replace(QChar::ParagraphSeparator, u'\n');
    const bool inlineScript = dialect_ == "HTML" && index > 0;
    code_.text()->showRecovered(inlineScript ? QStringLiteral("JavaScript")
                                             : dialect_,
                                display, sectionStart_ + 1);
    sectionLines_ = code_.text()->lineCount();
    if (opening_ && index == 0)
      listing_.showOriginal(*code_.text());
    listing_.selectBytecodeRow(sectionStart_);
  } else {
    code_.text()->showRecovered(language_, source_);
    listing_.showBytecode(instructions);
  }
  updateFunctionLabels();
  emit functionChanged();
}

void BytecodeView::updateFunctionLabels() {
  method_->setToolTip(Qt::convertFromPlainText(method_->currentText()));
  const auto index = method_->currentIndex();
  if (index < 0 && memberRead_ == MemberRead::Idle) {
    const auto message = tr("No readable code was found.");
    noInstructions_->setText(message);
    code_.text()->setRecoveryStatus(dialect() + QStringLiteral(" · ") +
                                    message);
    count_->clear();
    return;
  }
  const bool loading = index < 0;
  const auto function = loading ? QJsonObject() : methods_.at(index).toObject();
  const auto instructions = function["instructions"].toArray();
  const auto state = function["status"].toString();
  const bool original = state == QLatin1String("extracted_source");
  const bool available = function["source"].isString();
  QString status;
  if (loading)
    status = tr("Loading…");
  else if (original)
    status = tr("Original source");
  else if (state == QLatin1String("reconstructed_source"))
    status = tr("Recovered source");
  else if (available)
    status = tr("Partial recovery");
  else if (instructions.isEmpty())
    status = tr("Metadata only");
  else
    status = tr("Bytecode only");
  code_.text()->setRecoveryStatus(dialect() + QStringLiteral(" · ") + status);
  if (!available) {
    const QString detail = BytecodeReader::diagnostic(function);
    auto message = loading ? status : tr("No source could be recovered.");
    if (!detail.isEmpty())
      message += u'\n' + detail;
    noSource_->setText(message);
  }
  noSource_->setVisible(!available);
  copy_->setEnabled(available);
  save_->setEnabled(available || function["source_base64"].isString());
  instructionCount_->setText(
      instructions.isEmpty() ? QString()
                             : tr("Instructions: %1").arg(instructions.size()));
  copyListing_->setEnabled(webDocument() || !instructions.isEmpty());
  noInstructions_->setText(loading    ? status
                           : original ? tr("Source file · no bytecode")
                                      : tr("This function has no bytecode."));
  noInstructions_->setVisible(!webDocument() && instructions.isEmpty());
}

void BytecodeView::followInstruction() {
  if (active() && !following_ && usesListing())
    emit positionChanged();
  if (!active() || !synchronized_ || following_ || source_.isNull())
    return;
  if (webDocument()) {
    const int local = listing_.bytecodeRow() - sectionStart_;
    if (local >= 0 && local < sectionLines_) {
      const QScopedValueRollback guard(following_, true);
      code_.text()->setCursorLine(local);
    }
    return;
  }
  const auto *line = listing_.cursorLine();
  const int target = line ? line->row["source_line"].toInt() : 0;
  if (target > 0 && !mapsTo(line->row, code_.text()->cursorLine() + 1)) {
    const QScopedValueRollback guard(following_, true);
    code_.text()->setCursorLine(target - 1);
  }
}

void BytecodeView::followSource() {
  if (active() && !following_ && !usesListing())
    emit positionChanged();
  if (!active() || !synchronized_ || following_)
    return;
  const int line = code_.text()->cursorLine();
  if (webDocument()) {
    const QScopedValueRollback guard(following_, true);
    listing_.selectBytecodeRow(sectionStart_ + line);
    return;
  }
  const auto *current = listing_.cursorLine();
  if (current && mapsTo(current->row, line + 1))
    return;
  const int target = firstInstruction_.value(line, -1);
  if (target >= 0) {
    const QScopedValueRollback guard(following_, true);
    listing_.selectBytecodeRow(target);
  }
}

void BytecodeView::saveSource() {
  const auto suffix =
      webDocument() ? (dialect_ == "HTML" && method_->currentIndex() > 0
                           ? QStringLiteral("js")
                           : QFileInfo(path_).suffix())
      : language_ == "Python"                            ? QStringLiteral("py")
      : language_ == "CIL" || language_ == "WebAssembly" ? QStringLiteral("c")
                                                         : language_.toLower();
  const auto input = path_;
  const auto version = code_.text()->documentVersion();
  const auto file = QFileDialog::getSaveFileName(
      &code_, tr("Save source as…"),
      QFileInfo(input).completeBaseName() + QStringLiteral(".recovered.") +
          suffix,
      {}, nullptr, QFileDialog::DontConfirmOverwrite);
  if (!file.isEmpty() && input == path_ &&
      version == code_.text()->documentVersion())
    exportSource(file);
}

bool BytecodeView::exportSource(const QString &file) {
  if (!active() || !save_->isEnabled())
    return false;
  if (ProjectDatabase::sameFile(path_, file)) {
    emit notice(tr("Choose a different file to keep the input unchanged."), 1);
    return false;
  }
  const auto body = methods_.at(method_->currentIndex()).toObject();
  const auto bytes =
      body["source_base64"].isString()
          ? QByteArray::fromBase64(body["source_base64"].toString().toLatin1())
          : source_.toUtf8();
  QFile output(file);
  if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
    emit notice(output.errorString(), 2);
    return false;
  }
  if (output.write(bytes) != bytes.size() || !output.flush()) {
    const auto error = output.errorString();
    output.remove();
    emit notice(error, 2);
    return false;
  }
  return true;
}

} // namespace neverd::gui
