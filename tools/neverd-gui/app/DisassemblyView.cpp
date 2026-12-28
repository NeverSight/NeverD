#include "DisassemblyView.h"

#include "../ResourceLimits.h"
#include "AddressSpace.h"
#include "BidiText.h"
#include "GraphView.h"
#include "ListingView.h"
#include "Session.h"
#include "ShrinkableRow.h"
#include "Theme.h"

#include <QHelpEvent>
#include <QLabel>
#include <QPainter>
#include <QStackedWidget>
#include <QTextDocument>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>
#include <iterator>

namespace neverd::gui {
namespace {
constexpr int FileOffsetDigits = 8;

// Elide only the paint, never the selectable location or the accessible text.
class LocationStatus final : public QLabel {
public:
  explicit LocationStatus(QWidget *parent) : QLabel(parent) {
    setTextFormat(Qt::PlainText);
    setTextInteractionFlags(Qt::TextSelectableByMouse);
    makeStatusLine(*this);
  }

protected:
  void paintEvent(QPaintEvent *event) override {
    if (hasSelectedText() || sizeHint().width() <= width()) {
      QLabel::paintEvent(event);
      return;
    }
    QFrame::paintEvent(event);
    QPainter painter(this);
    painter.setPen(palette().color(foregroundRole()));
    painter.drawText(contentsRect(), alignment() | Qt::TextSingleLine,
                     fontMetrics().elidedText(text(), Qt::ElideRight,
                                              contentsRect().width()));
  }

  bool event(QEvent *event) override {
    if (event->type() == QEvent::ToolTip && sizeHint().width() > width()) {
      auto *help = static_cast<QHelpEvent *>(event);
      QToolTip::showText(help->globalPos(), Qt::convertFromPlainText(text()),
                         this);
      return true;
    }
    return QLabel::event(event);
  }
};
} // namespace

DisassemblyView::DisassemblyView(Session &session, const AddressSpace &space,
                                 QWidget *parent)
    : QWidget(parent), session_(session), space_(space),
      stack_(new QStackedWidget(this)),
      listing_(new ListingView(session, space, this)),
      graph_(new GraphView(session, this)), status_(new LocationStatus(this)) {
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  stack_->addWidget(listing_);
  stack_->addWidget(graph_);
  layout->addWidget(stack_, 1);
  layout->addWidget(status_);
  const auto applyFont = [this] {
    QFont font = Theme::instance().codeFont();
    status_->setFont(font);
  };
  applyFont();
  connect(&Theme::instance(), &Theme::changed, this, applyFont);
  connect(listing_, &ListingView::cursorChanged, this, [this] {
    if (listing_->displaysBytecode())
      updateStatus();
  });
  connect(listing_, &ListingView::locationChanged, this, [this](Address a) {
    updateStatus();
    emit locationChanged(a);
  });
  connect(graph_, &GraphView::locationChanged, this, [this](Address a) {
    updateStatus();
    emit locationChanged(a);
  });
  connect(listing_, &ListingView::navigateRequested, this,
          &DisassemblyView::navigateRequested);
  connect(graph_, &GraphView::navigateRequested, this,
          &DisassemblyView::navigateRequested);
  connect(listing_, &ListingView::contextMenuRequested, this,
          &DisassemblyView::contextMenuRequested);
  connect(graph_, &GraphView::contextMenuRequested, this,
          &DisassemblyView::contextMenuRequested);
  connect(graph_, &GraphView::statusChanged, this, [this](const QString &text) {
    if (graphMode() && !text.isEmpty())
      status_->setText(text);
    else
      updateStatus();
  });
  connect(&session_, &Session::unloaded, this, [this] {
    disconnect(graphNavigation_);
    disconnect(graphAfterJumpConnection_);
    graphAfterJump_ = false;
    restoring_ = false;
    history_.clear();
    historyIndex_ = 0;
    status_->clear();
    emit historyChanged();
  });
}

bool DisassemblyView::graphMode() const {
  return stack_->currentWidget() == graph_;
}

void DisassemblyView::setGraphMode(bool graph) {
  if (!graph) {
    disconnect(graphAfterJumpConnection_);
    graphAfterJump_ = false;
  }
  if (graph == graphMode())
    return;
  disconnect(graphNavigation_);
  if (graph) {
    // A jump still loading decides the function: switch once it lands.
    if (listing_->jumpPending()) {
      if (!graphAfterJump_) {
        graphAfterJump_ = true;
        graphAfterJumpConnection_ = connect(
            listing_, &ListingView::jumpSettled, this,
            [this] {
              graphAfterJump_ = false;
              setGraphMode(true);
            },
            Qt::SingleShotConnection);
      }
      return;
    }
    const auto function = listing_->currentFunction();
    const auto address = listing_->currentAddress();
    if (!function) {
      emit session_.message(
          tr("Graph view requires a location inside a function."), 1);
      return;
    }
    stack_->setCurrentWidget(graph_);
    if (graph_->function() == function && graph_->loaded())
      graph_->setCursorAddress(address.value_or(*function));
    else
      graph_->showFunction(*function, address);
  } else {
    const auto address = graph_->currentAddress();
    stack_->setCurrentWidget(listing_);
    if (address)
      listing_->jumpTo(*address);
  }
  focusContent();
  updateStatus();
  emit graphModeChanged(graph);
}

void DisassemblyView::focusContent() {
  stack_->currentWidget()->setFocus(Qt::OtherFocusReason);
}

void DisassemblyView::remember(Address address) {
  if (restoring_)
    return;
  if (historyIndex_ < history_.size())
    history_.resize(historyIndex_ + 1);
  if (history_.empty() || history_.back() != address)
    history_.push_back(address);
  if (history_.size() > ::neverd::limits::gui::kDisassemblyViewMaxHistory)
    history_.erase(history_.begin());
  historyIndex_ = history_.size() - 1;
  emit historyChanged();
}

void DisassemblyView::moveStopToCursor() {
  // A jump still on its way has not moved.
  if (const auto current = currentAddress();
      current && !history_.empty() && history_[historyIndex_] != *current &&
      !listing_->jumpPending())
    history_[historyIndex_] = *current;
}

void DisassemblyView::navigate(Address address, bool record,
                               std::optional<Address> from) {
  disconnect(graphNavigation_);
  if (record) {
    moveStopToCursor();
    // Record where we were, then where we go, so Esc returns here. A code
    // window pinned elsewhere supplies its own origin, a stop of its own.
    if (const auto current = from ? from : currentAddress()) {
      if (history_.empty() || history_[historyIndex_] != *current)
        remember(*current);
    }
    remember(address);
  }
  if (graphMode()) {
    if (!graph_->setCursorAddress(address)) {
      // Another function: follow it in the graph if it is code.
      graphNavigation_ = connect(
          listing_, &ListingView::locationChanged, this,
          [this, address](Address) {
            if (const auto function = listing_->currentFunction())
              graph_->showFunction(*function, address);
            else
              setGraphMode(false);
          },
          Qt::SingleShotConnection);
      listing_->jumpTo(address);
    } else {
      // Supersede any older function lookup, including the hidden listing's
      // selection, when the new address is already present in this graph.
      if (listing_->jumpPending())
        listing_->jumpTo(address);
      emit locationChanged(address);
    }
  } else if (!listing_->revealItem(address)) {
    if (record) {
      const auto *region = space_.regionOf(address);
      if (region && region->exec)
        session_.prefetchListedSource(address);
    }
    listing_->jumpTo(address);
  }
  updateStatus();
}

void DisassemblyView::goBack(std::size_t steps) {
  if (steps > 0 && steps <= historyIndex_)
    goToStop(historyIndex_ - steps);
}

void DisassemblyView::goForward(std::size_t steps) {
  if (steps > 0 && steps < history_.size() - historyIndex_)
    goToStop(historyIndex_ + steps);
}

std::vector<Address> DisassemblyView::stops(bool forward) const {
  if (forward)
    return {history_.begin() + std::min(historyIndex_ + 1, history_.size()),
            history_.end()};
  return {std::make_reverse_iterator(history_.begin() + historyIndex_),
          history_.rend()};
}

void DisassemblyView::goToStop(std::size_t index) {
  // Back returns to where the jump began, and Forward to where the user left
  // this stop, such as a row clicked in the code the jump opened.
  moveStopToCursor();
  historyIndex_ = index;
  restoring_ = true;
  navigate(history_[historyIndex_], false);
  restoring_ = false;
  emit historyChanged();
}

std::optional<Address> DisassemblyView::currentAddress() const {
  return graphMode() ? graph_->currentAddress() : listing_->currentAddress();
}

std::optional<Address> DisassemblyView::currentItem() const {
  return graphMode() ? graph_->currentAddress() : listing_->currentItem();
}

std::optional<Address> DisassemblyView::currentFunction() const {
  return graphMode() ? graph_->function() : listing_->currentFunction();
}

QString DisassemblyView::currentFunctionName() const {
  return listing_->currentFunctionName();
}

std::optional<Address> DisassemblyView::operandTarget() const {
  return graphMode() ? graph_->operandTarget() : listing_->operandTarget();
}

std::optional<int> DisassemblyView::currentOperand() const {
  return graphMode() ? std::nullopt : listing_->currentOperand();
}

bool DisassemblyView::onInstruction() const {
  if (graphMode())
    return graph_->currentAddress().has_value();
  const auto *line = listing_->cursorLine();
  return line && line->kind == QLatin1String("insn");
}

bool DisassemblyView::onData() const {
  const auto *line = graphMode() ? nullptr : listing_->cursorLine();
  return line && line->kind == QLatin1String("data");
}

InstructionText DisassemblyView::currentInstruction() const {
  return graphMode() ? graph_->currentInstruction()
                     : listing_->currentInstruction();
}

QString DisassemblyView::currentToken() const {
  return graphMode() ? graph_->currentToken() : listing_->currentToken();
}

QString DisassemblyView::selectedText() const {
  return graphMode() ? graph_->currentRowText() : listing_->selectedText();
}

QString DisassemblyView::copyText() const {
  return graphMode() ? graph_->copyText() : listing_->copyText();
}

void DisassemblyView::addDocumentBar(QWidget *bar) {
  static_cast<QVBoxLayout *>(layout())->insertWidget(0, bar);
}

void DisassemblyView::addressSpaceChanged() {
  listing_->viewport()->update();
  updateStatus();
}

void DisassemblyView::updateStatus() {
  if (listing_->displaysBytecode()) {
    const auto *line = listing_->cursorLine();
    if (!line) {
      status_->clear();
      return;
    }
    const auto &instruction = line->row;
    if (!instruction.contains("pc")) {
      status_->setText(tr("Line %1").arg(instruction["original_line"].toInt()));
      return;
    }
    QString text =
        leftToRight(QStringLiteral("PC %1").arg(instruction["pc"].toInteger()));
    if (instruction["offset"].isDouble())
      text +=
          tr(" · Offset %1")
              .arg(leftToRight(hexAddress(instruction["offset"].toInteger())));
    if (const int original = instruction["original_line"].toInt(); original > 0)
      text += tr(" · Original line %1").arg(original);
    status_->setText(text);
    return;
  }
  const auto address = currentAddress();
  if (!address) {
    status_->clear();
    return;
  }
  const int digits = session_.bitness() == 64 ? 16 : 8;
  const auto offset = space_.fileOffsetOf(*address);
  QString location;
  const auto function = currentFunction();
  if (function) {
    const QString name = listing_->currentFunctionName();
    const QString base =
        name.isEmpty() ? QStringLiteral("sub_") + displayAddress(*function)
                       : name;
    location = *address == *function ? base
                                     : base + QStringLiteral("+") +
                                           displayAddress(*address - *function);
  } else if (const auto *region = space_.regionOf(*address)) {
    location =
        region->name + QLatin1Char(':') + displayAddress(*address, digits);
  }
  QString text = QStringLiteral("%1 %2: %3")
                     .arg(offset ? displayAddress(*offset, FileOffsetDigits)
                                 : QStringLiteral("--------"),
                          displayAddress(*address, digits), location);
  if (graphMode())
    text.prepend(QStringLiteral("%1% ").arg(graph_->zoom() * 100, 0, 'f', 0));
  if (!syncName_.isEmpty())
    text += tr(" (Synchronized with %1)").arg(syncName_);
  status_->setText(text);
}

} // namespace neverd::gui
