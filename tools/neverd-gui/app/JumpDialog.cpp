#include "JumpDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "Address.h"
#include "ChooserView.h"
#include "DiagnosticText.h"
#include "EmptyState.h"
#include "FlowLayout.h"
#include "IconLabel.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "KeepTranslated.h"
#include "ListingView.h"
#include "Resolve.h"
#include "SecondaryTextDelegate.h"
#include "Session.h"
#include "WorkbenchStyle.h"

#include <QDialogButtonBox>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMetaObject>
#include <QPalette>
#include <QPushButton>
#include <QResizeEvent>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyle>
#include <QVBoxLayout>

namespace neverd::gui {
namespace {
constexpr char HistoryKey[] = "jump/history";
constexpr int AddressRole = Qt::UserRole;

// A uniform list caches the row height across splitter drags. Only
// relayout when the address switches between one and two lines.
class JumpMatches final : public QListWidget {
public:
  using QListWidget::QListWidget;

  QSize minimumSizeHint() const override {
    auto size = QListWidget::minimumSizeHint();
    // A stacked preview can leave only two rows on a scaled desktop.
    // Qt keeps a row of overlap when paging through the list.
    const int rows = ::neverd::limits::gui_config::kJumpDialogPageRows;
    if (count() >= rows)
      size.setHeight(
          qMax(size.height(), rows * sizeHintForRow(0) + 2 * frameWidth()));
    return size;
  }

protected:
  void resizeEvent(QResizeEvent *event) override {
    QListWidget::resizeEvent(event);
    if (event->size().width() == event->oldSize().width() || !count() ||
        sizeHintForRow(0) == visualItemRect(item(0)).height())
      return;
    // Keep a visible target in view, but don't pull someone who scrolled
    // away from it back to the selection.
    auto *current = currentItem();
    const bool visible =
        current && viewport()->rect().intersects(visualItemRect(current));
    doItemsLayout();
    if (visible)
      scrollToItem(current);
  }
};

// A preview narrower than the match list can show just the gutter.
// Rotate the same panes so selection, focus and divider sizes survive.
class JumpPanes final : public QSplitter {
public:
  using QSplitter::QSplitter;

protected:
  void resizeEvent(QResizeEvent *event) override {
    const auto direction =
        event->size().width() <
                2 * ::neverd::limits::gui_config::kJumpDialogListWidth
            ? Qt::Vertical
            : Qt::Horizontal;
    if (direction != orientation())
      setOrientation(direction);
    QSplitter::resizeEvent(event);
  }
};
} // namespace

JumpTarget::JumpTarget(const QIcon &icon, int bitness, QWidget *parent)
    : QWidget(parent), label_(new QLabel(this)),
      digits_(bitness == 64 ? 16 : 8) {
  auto *layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(
      ::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing / 2);
  // The destination is the result. Only the count beside it is metadata.
  label_->setObjectName(QStringLiteral("jumpTarget"));
  label_->setTextFormat(Qt::PlainText);
  label_->setLayoutDirection(Qt::LeftToRight);
  label_->setFont(codeColumnFont());
  label_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  layout->addWidget(new IconLabel(icon, this));
  layout->addWidget(label_);
  hide();
}

void JumpTarget::setAddress(std::optional<Address> address) {
  label_->setText(address ? displayAddress(*address, digits_) : QString());
  setVisible(address.has_value());
}

void JumpDialog::remember(const QString &text) {
  if (text.trimmed().isEmpty())
    return;
  QSettings settings;
  auto history = settings.value(HistoryKey).toStringList();
  history.removeAll(text);
  history.prepend(text);
  while (history.size() > ::neverd::limits::gui::kJumpDialogMaxHistory)
    history.removeLast();
  settings.setValue(HistoryKey, history);
}

JumpDialog::JumpDialog(Session &session, const AddressSpace &space,
                       std::optional<Address> here, QWidget *parent)
    : WrappingDialog(parent), session_(session), input_(makeFilterEdit(this)),
      matches_(new JumpMatches(this)), hint_(new QLabel(this)),
      preview_(new ListingView(session, space, this)), here_(here) {
  setWindowIcon(icon(QStringLiteral("jump")));
  activateOnReturn(*matches_);
  resize(::neverd::limits::gui_config::kJumpDialogWidth,
         ::neverd::limits::gui_config::kJumpDialogHeight);
  auto *layout = new QVBoxLayout(this);
  input_->setObjectName(QStringLiteral("jumpInput"));
  // The list knows its page size. Handle the ends of single steps first:
  // unlike the command palette, Up can return to the typed expression.
  navigateFromFilter(*input_, *matches_);
  input_->installEventFilter(this);
  layout->addWidget(input_);
  // Keep history and search results at the same scale as chooser rows.
  namespace config = ::neverd::limits::gui_config;
  const int side = config::kWorkbenchStyleSmallIconSize;
  matches_->setObjectName(QStringLiteral("jumpMatches"));
  matches_->setIconSize(QSize(side, side));
  matches_->setUniformItemSizes(true);
  // Clicking a suggestion previews it without taking the typing caret.
  matches_->setFocusPolicy(Qt::TabFocus);
  // Offsets and overloads often differ only at the end of a long name.
  matches_->setTextElideMode(Qt::ElideMiddle);
  // Narrow matches keep the full address beneath the name.
  const auto addresses = codeColumnFont();
  // A splitter can still collapse the list, but while visible it
  // needs room for one complete address even with a scrollbar.
  const auto sample = displayAddress(0, session.bitness() == 64 ? 16 : 8);
  const QFontMetrics metrics(addresses);
  const int addressWidth = metrics.horizontalAdvance(sample);
  matches_->setMinimumWidth(
      addressWidth + side + config::kSecondaryTextDelegateSecondaryGap +
      2 * config::kSecondaryTextDelegateSecondaryMargin +
      matches_->style()->pixelMetric(QStyle::PM_ScrollBarExtent));
  auto *names = new SecondaryTextDelegate(addresses, matches_,
                                          SecondaryTextDelegate::Hint::Address);
  matches_->setItemDelegate(names);
  // The preview shows where Enter goes while the typing stays in the field.
  preview_->setObjectName(QStringLiteral("jumpPreview"));
  preview_->setFocusPolicy(Qt::NoFocus);
  // The target marks the destination. The empty pane describes a preview,
  // not a second destination.
  previewHint_ =
      emptyStateLabel(*preview_, {}, icon(QStringLiteral("subviews")));
  previewHint_->setObjectName(QStringLiteral("jumpPreviewHint"));
  // Only disassembly needs an arrow gutter and the zoomed code font.
  // Keep the prompt centered on one uninterrupted surface.
  preview_->viewport()->layout()->setContentsMargins(0, 0, 0, 0);
  preview_->viewport()->installEventFilter(this);
  const int inset = config::kWorkbenchStyleDialogSpacing;
  previewHint_->setContentsMargins(inset, 0, inset, 0);
  previewHint_->setBackgroundRole(QPalette::Base);
  previewHint_->setAutoFillBackground(true);
  // Keep the initial list width side by side. When stacked, share the
  // height rather than reserving the same pixel count for the list.
  auto policy = matches_->sizePolicy();
  policy.setVerticalStretch(1);
  matches_->setSizePolicy(policy);
  auto *split = new JumpPanes(Qt::Horizontal, this);
  split->addWidget(matches_);
  split->addWidget(preview_);
  split->setStretchFactor(1, 1);
  split->setSizes({::neverd::limits::gui_config::kJumpDialogListWidth,
                   ::neverd::limits::gui_config::kJumpDialogWidth -
                       ::neverd::limits::gui_config::kJumpDialogListWidth});
  layout->addWidget(split, 1);
  // The address and count can share the whole width above the buttons.
  // Neither should collapse into a thin column between a target and Jump.
  auto *footer = new FlowLayout;
  auto *context = new QHBoxLayout;
  target_ = new JumpTarget(windowIcon(), session_.bitness(), this);
  target_->setMinimumSize(addressWidth + side + target_->layout()->spacing(),
                          qMax(side, metrics.height()));
  context->addWidget(target_);
  hint_->setObjectName(QStringLiteral("jumpStatus"));
  hint_->setProperty("statusLine", true);
  hint_->setTextFormat(Qt::PlainText);
  hint_->setWordWrap(true);
  context->addWidget(hint_, 1);
  footer->addLayout(context);
  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  footer->addWidget(buttons);
  footer->setAlignment(buttons, Qt::AlignTrailing);
  layout->addLayout(footer);
  connect(buttons, &QDialogButtonBox::accepted, this, &JumpDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(matches_, &QListWidget::itemActivated, this, [this] { accept(); });
  auto *ok = buttons->button(QDialogButtonBox::Ok);
  // The button box restores its standard labels after the dialog translates.
  keepTranslated(*ok, [ok] { ok->setText(tr("Jump")); });
  ok->setEnabled(false);
  connect(matches_, &QListWidget::itemSelectionChanged, this, [this, ok] {
    ok->setEnabled(!destination().isEmpty());
    updatePreview();
  });
  debounce_.setSingleShot(true);
  debounce_.setInterval(::neverd::limits::gui::kJumpDialogSearchDebounceMs);
  connect(&debounce_, &QTimer::timeout, this, &JumpDialog::search);
  const auto refresh = [this, ok, names] {
    // Retire both requests immediately. Clearing the list is not a user
    // selection and must not start a second lookup ahead of the debounce.
    ++serial_;
    ++previewSerial_;
    debounce_.stop();
    const QSignalBlocker blocker(matches_);
    matches_->clear();
    preview_->clear();
    target_->setAddress(std::nullopt);
    unresolved_ = false;
    namesPending_ = false;
    namesError_.clear();
    previewHint_->clear();
    previewHint_->show();
    preview_->setAccessibleDescription({});
    hint_->clear();
    const auto term = input_->text().trimmed();
    const bool empty = term.isEmpty();
    names->setSearchWords(empty ? QStringList{} : QStringList{term});
    ok->setEnabled(!empty);
    if (empty)
      showRecent();
    else
      debounce_.start();
  };
  connect(input_, &QLineEdit::textChanged, this, refresh);
  matches_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(matches_, &QListWidget::customContextMenuRequested, this,
          [this, refresh](const QPoint &point) {
            // Search results share the list but are not saved jumps.
            if (!input_->text().trimmed().isEmpty() || !matches_->count())
              return;
            auto *menu = new QMenu(this);
            menu->setAttribute(Qt::WA_DeleteOnClose);
            menu->addAction(rowIcon(QStringLiteral("output_clear")),
                            tr("Clear jump history"), this, [this, refresh] {
                              QSettings().remove(HistoryKey);
                              // The field is already empty. Retire the selected
                              // preview just as a change of expression would.
                              refresh();
                              input_->setFocus();
                            });
            menu->popup(matches_->viewport()->mapToGlobal(point));
          });
  retranslate();
  showRecent();
}

void JumpDialog::retranslate() {
  setWindowTitle(tr("Jump anywhere"));
  input_->setPlaceholderText(
      tr("Address, name or expression (0x401000, main, sub_401000+10)"));
  input_->setAccessibleName(windowTitle());
  input_->setToolTip(
      tr("Enter jumps to the expression; arrows choose a match."));
  input_->setAccessibleDescription(input_->toolTip());
  previewHint_->setFont(font());
}

void JumpDialog::changeEvent(QEvent *event) {
  WrappingDialog::changeEvent(event);
  if (event->type() == QEvent::LanguageChange)
    retranslate();
  if (event->type() == QEvent::LanguageChange ||
      event->type() == QEvent::LayoutDirectionChange)
    updatePanes();
}

void JumpDialog::showRecent() {
  // Recent jumps while nothing is typed.
  const auto font = codeColumnFont();
  for (const auto &text : QSettings().value(HistoryKey).toStringList()) {
    auto *item = new QListWidgetItem(rowIcon(QStringLiteral("palette_repeat")),
                                     text, matches_);
    item->setFont(font);
    item->setData(AddressRole, text);
  }
  updatePanes();
}

void JumpDialog::search() {
  const QString text = input_->text().trimmed();
  const quint64 serial = ++serial_;
  namesPending_ = !text.isEmpty() && session_.loaded();
  updatePreview();
  if (!namesPending_)
    return;
  session_.read(
      QStringLiteral("names"),
      {{"filter", text},
       {"limit", ::neverd::limits::gui::kJumpDialogMaxMatches},
       {"sort", "name"}},
      this,
      [this, serial](const QJsonObject &payload) {
        if (serial != serial_)
          return;
        const int digits = session_.bitness() == 64 ? 16 : 8;
        for (const auto &value : payload.value("items").toArray()) {
          const auto row = value.toObject();
          const auto address = addressValue(row.value("address"));
          if (!address)
            continue;
          auto *item =
              new QListWidgetItem(symbolRowIcon(row.value("kind").toString()),
                                  row.value("name").toString(), matches_);
          const auto label = displayAddress(*address, digits);
          item->setData(SecondaryTextDelegate::SecondaryTextRole, label);
          item->setData(Qt::AccessibleDescriptionRole, label);
          item->setData(AddressRole, hexAddress(*address));
        }
        namesPending_ = false;
        totalMatches_ = payload.value("total").toInt();
        updatePanes();
      },
      [this, serial](const QString &, const QString &message) {
        if (serial != serial_)
          return;
        namesPending_ = false;
        namesError_ = message;
        updatePanes();
      });
}

QString JumpDialog::destination() const {
  const auto selected = matches_->selectedItems();
  return selected.isEmpty() ? input_->text().trimmed()
                            : selected.first()->data(AddressRole).toString();
}

void JumpDialog::updatePanes() {
  // The listing paints a gutter even with no rows. Keep the empty paper
  // over it while typing, but reveal a resolved preview without waiting
  // for the name search to finish.
  previewHint_->setVisible(target_->isHidden());
  // A valid expression need not match a name. Wait for both answers
  // before reporting a miss, and give a lone preview the whole splitter.
  if (namesPending_ || debounce_.isActive())
    return;
  const bool rows = matches_->count() > 0;
  const bool recent = input_->text().trimmed().isEmpty();
  const auto *selected = matches_->selectedItems().value(0);
  matches_->setVisible(rows);
  // Translate the original total or diagnostic, never the page size.
  // In history the empty pane already explains how to choose a row.
  QString status;
  if (recent && !rows)
    status = input_->toolTip();
  else if (recent && selected)
    status = QStringLiteral("%1 / %2")
                 .arg(matches_->row(selected) + 1)
                 .arg(matches_->count());
  else if (!recent && rows)
    status = tr("%n matches", "", totalMatches_);
  else if (!namesError_.isEmpty())
    status = workerDiagnostic("names", namesError_);
  // Let the count wrap above the buttons before the address arrives. Otherwise
  // each new selection collapses and then restores that row in a narrow dialog.
  auto policy = target_->sizePolicy();
  policy.setRetainSizeWhenHidden(rows && !status.isEmpty());
  target_->setSizePolicy(policy);
  hint_->setText(status);
  // A numeric position has no strong text direction. Anchor it to the
  // trailing edge of the dialog, not the direction of the digits.
  hint_->setAlignment(QStyle::visualAlignment(
      layoutDirection(),
      (rows ? Qt::AlignTrailing : Qt::AlignLeading) | Qt::AlignVCenter));
  QString message;
  if (recent && !selected)
    message =
        rows ? tr("Press ↓ to preview a recent jump") : tr("No recent jumps");
  else if (unresolved_)
    message = rows && !selected ? tr("Press ↓ to preview a match")
                                : tr("No destination found");
  previewHint_->setText(message);
  preview_->setAccessibleDescription(message);
}

void JumpDialog::updatePreview() {
  const quint64 serial = ++previewSerial_;
  const QString text = destination();
  unresolved_ = false;
  // The prompt is transparent to mouse events. Retire the last listing
  // before resolving another row, not just after a failed lookup.
  if (!target_->isHidden())
    preview_->clear();
  target_->setAddress(std::nullopt);
  updatePanes();
  if (text.isEmpty() || !session_.loaded())
    return;
  // The expression resolves as Enter resolves it; text that names nothing
  // yet shows nothing rather than an older place.
  resolveExpression(
      session_, this, text, here_,
      [this, serial](std::optional<Address> value, const QString &) {
        if (serial != previewSerial_)
          return;
        target_->setAddress(value);
        unresolved_ = !value;
        if (value)
          preview_->jumpTo(*value);
        updatePanes();
      });
}

bool JumpDialog::eventFilter(QObject *object, QEvent *event) {
  // A splitter cannot see the wrapped prompt inside a scroll area. Fit the
  // viewport after the resize, and release the space once the prompt is gone.
  if ((event->type() == QEvent::Resize ||
       event->type() == QEvent::LayoutRequest) &&
      object == preview_->viewport()) {
    QMetaObject::invokeMethod(
        preview_,
        [view = preview_] {
          auto *viewport = view->viewport();
          if (!viewport->isVisible())
            return;
          const int text =
              viewport->layout()->totalHeightForWidth(viewport->width());
          const int height = text + view->height() - viewport->height();
          const int floor =
              height > view->minimumSizeHint().height() ? height : 0;
          if (view->minimumHeight() != floor)
            view->setMinimumHeight(floor);
        },
        Qt::QueuedConnection);
  }
  if (object == input_ && event->type() == QEvent::KeyPress) {
    const auto *key = static_cast<QKeyEvent *>(event);
    if (!(key->modifiers() & ~Qt::KeypadModifier)) {
      const int row = matches_->currentRow();
      if (key->key() == Qt::Key_Up && row <= 0) {
        matches_->setCurrentRow(-1);
        return true;
      }
      if (key->key() == Qt::Key_Down) {
        // Tab can give the list a current row without selecting it.
        // Let the list's normal Down choose and reveal the first result.
        if (row >= 0 && !matches_->currentItem()->isSelected()) {
          matches_->setCurrentRow(-1);
          return false;
        }
        if (row == matches_->count() - 1)
          return true;
      }
    }
  }
  return WrappingDialog::eventFilter(object, event);
}

void JumpDialog::accept() {
  result_ = destination();
  if (result_.isEmpty())
    return;
  remember(input_->text().trimmed().isEmpty() ? result_
                                              : input_->text().trimmed());
  QDialog::accept();
}

} // namespace neverd::gui
