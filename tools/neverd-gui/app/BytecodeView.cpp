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
#include "DisassemblyView.h"
#include "ElidedLabel.h"
#include "EmptyState.h"
#include "IconLabel.h"
#include "Icons.h"
#include "ListingView.h"
#include "ProjectDatabase.h"
#include "Session.h"
#include "ShrinkableRow.h"
#include "SingleLineText.h"
#include "WorkbenchStyle.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPromise>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QStackedLayout>
#include <QStandardItemModel>
#include <QTextDocument>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>
#include <memory>

namespace neverd::gui {
namespace {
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
  filter_ = new QLineEdit(this);
  filter_->setObjectName(QStringLiteral("bytecodeFilter"));
  filter_->setClearButtonEnabled(true);
  filter_->addAction(icon("filter"), QLineEdit::LeadingPosition);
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
  connect(method_, &QComboBox::currentIndexChanged, this,
          &BytecodeView::showFunction);
  connect(tree_->selectionModel(), &QItemSelectionModel::currentChanged, this,
          [this](const QModelIndex &current) {
            if (current.isValid())
              method_->setCurrentIndex(proxy_->mapToSource(current).row());
          });
  connect(filter_, &QLineEdit::textChanged, this, [this](const QString &text) {
    const QSignalBlocker block(tree_->selectionModel());
    proxy_->setFilterFixedString(text.trimmed());
    selectRow();
  });
  connect(filter_, &QLineEdit::returnPressed, this, [this] {
    if (proxy_->rowCount()) {
      tree_->setCurrentIndex(proxy_->index(0, 0));
      tree_->setFocus();
    }
  });
  connect(qApp, &QApplication::focusChanged, this,
          [this](QWidget *, QWidget *current) {
            if (!active() || !current)
              return;
            const bool left =
                current == &listing_ || listing_.isAncestorOf(current);
            if (!left && current != code_.text() &&
                !code_.isAncestorOf(current) && !isAncestorOf(current))
              return; // A chat or menu took focus. Keep the last pane.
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
  const bool wholeFile = listingActive_ && webDocument();
  const auto body = methods_.at(wholeFile ? 0 : i).toObject();
  const bool instructions = listingActive_ && !webDocument();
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
      listingActive_ ? listing_.selectedText() : code_.text()->selectedText();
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
  const int id = position["component"].toInt(-1);
  const int member = component_->findData(id);
  if (member < 0)
    return QtFuture::makeReadyValueFuture(false);
  // A new, even immediately resolvable, destination supersedes a pending one.
  session_.queries().unsubscribeOwner(this);
  if (member == component_->currentIndex())
    return QtFuture::makeReadyValueFuture(
        reveal(position, member, methods_, currentRoot_));
  if (initialMembers_.contains(id))
    return QtFuture::makeReadyValueFuture(
        reveal(position, member, initialMembers_.value(id), initialRoot_));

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
      [this, pending, version, position, member](const QJsonObject &report,
                                                 const QString &error) {
        if (!active() || code_.text()->documentVersion() != version ||
            session_.opening())
          return;
        const bool shown =
            error.isEmpty() &&
            reveal(position, member, report["functions"].toArray(),
                   report["root"].toInt(-1));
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
  int index = 0;
  for (; index < rows.size(); ++index)
    if (rows.at(index).toObject()["id"] == position["function"])
      break;
  if (index == rows.size())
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
  if (member != component_->currentIndex()) {
    const QSignalBlocker guard(component_);
    component_->setCurrentIndex(member);
    component_->setToolTip(Qt::convertFromPlainText(component_->currentText()));
    showFunctions(rows, root);
  }
  filter_->clear();
  method_->setCurrentIndex(index);
  if (source) {
    code_.text()->setFocus();
    code_.text()->setCursorLine(offset);
  } else {
    listing_.setFocus();
    listing_.selectBytecodeRow(offset);
  }
  return true;
}

void BytecodeView::focusFilter() {
  filter_->setFocus(Qt::ShortcutFocusReason);
  filter_->selectAll();
}

void BytecodeView::stepFunction(bool forward) {
  const auto row = tree_->currentIndex().row();
  const auto next =
      forward ? row + 1 : (row < 0 ? proxy_->rowCount() : row) - 1;
  if (const auto index = proxy_->index(next, 0); index.isValid())
    tree_->setCurrentIndex(index);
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
  session_.queries().unsubscribeOwner(this);
  const int id = component_->currentData().toInt();
  component_->setToolTip(Qt::convertFromPlainText(component_->currentText()));
  // Retain the opening report and just the selected member, not every
  // report the reader visits in a large archive.
  memberRead_ =
      initialMembers_.contains(id) ? MemberRead::Idle : MemberRead::Waiting;
  showFunctions(initialMembers_.value(id), initialRoot_);
  readMemberWhenReady();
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
        for (const auto &entry : report["components"].toArray()) {
          const auto component = entry.toObject();
          if (component["id"].toInt() == id) {
            components_[id] = component;
            break;
          }
        }
        showFunctions(report["functions"].toArray(), report["root"].toInt(-1));
      });
}

void BytecodeView::componentFailed(const QString &reason) {
  memberRead_ = MemberRead::Idle;
  noSource_->setText(reason);
  updateFunctionLabels();
  emit notice(reason, 1);
}

void BytecodeView::showFunctions(const QJsonArray &rows, int rootId) {
  methods_ = rows;
  currentRoot_ = rootId;
  const QSignalBlocker block(method_);
  const QSignalBlocker selection(tree_->selectionModel());
  filter_->clear();
  model_->clear();
  int current = 0;
  for (const auto &entry : rows) {
    const auto function = entry.toObject();
    const auto itemId = function["id"].toInt();
    const bool root = currentRoot_ == itemId;
    if (root)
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
  if (active() && !following_ && listingActive_)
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
  if (active() && !following_ && !listingActive_)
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
