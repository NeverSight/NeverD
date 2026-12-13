#include "JumpDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "Address.h"
#include "EmptyState.h"
#include "Icons.h"
#include "ItemViewActivation.h"
#include "ListingView.h"
#include "Resolve.h"
#include "SecondaryTextDelegate.h"
#include "Session.h"
#include "Theme.h"

#include <QDialogButtonBox>
#include <QFontInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyle>
#include <QVBoxLayout>

namespace neverd::gui {
namespace {
constexpr char HistoryKey[] = "jump/history";
constexpr int AddressRole = Qt::UserRole;
} // namespace

JumpTarget::JumpTarget(const QIcon &icon, int bitness, QWidget *parent)
    : QWidget(parent), label_(new QLabel(this)),
      digits_(bitness == 64 ? 16 : 8) {
  auto *layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  auto *symbol = new QLabel(this);
  const int side = style()->pixelMetric(QStyle::PM_SmallIconSize);
  symbol->setPixmap(icon.pixmap(side, side));
  label_->setObjectName(QStringLiteral("jumpTarget"));
  label_->setProperty("statusLine", true);
  label_->setTextFormat(Qt::PlainText);
  label_->setLayoutDirection(Qt::LeftToRight);
  label_->setFont(Theme::defaultCodeFont());
  label_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  layout->addWidget(symbol);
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
    : QDialog(parent), session_(session), input_(new QLineEdit(this)),
      matches_(new QListWidget(this)), hint_(new QLabel(this)),
      preview_(new ListingView(session, space, this)), here_(here) {
  setWindowTitle(tr("Jump anywhere"));
  setWindowIcon(icon(QStringLiteral("jump")));
  activateOnReturn(*matches_);
  resize(::neverd::limits::gui_config::kJumpDialogWidth,
         ::neverd::limits::gui_config::kJumpDialogHeight);
  auto *layout = new QVBoxLayout(this);
  input_->setPlaceholderText(
      tr("Address, name or expression (0x401000, main, sub_401000+10)"));
  input_->setAccessibleName(windowTitle());
  input_->setClearButtonEnabled(true);
  input_->setFont(Theme::instance().codeFont());
  input_->installEventFilter(this);
  layout->addWidget(input_);
  matches_->setUniformItemSizes(true);
  // Names read in the list's font; their addresses line up at the right.
  QFont addresses = Theme::instance().codeFont();
  addresses.setPointSizeF(QFontInfo(matches_->font()).pointSizeF());
  matches_->setItemDelegate(new SecondaryTextDelegate(
      addresses, matches_, SecondaryTextDelegate::SelectedHint::FullContrast));
  // The preview shows where Enter goes while the typing stays in the field.
  preview_->setObjectName(QStringLiteral("jumpPreview"));
  preview_->setFocusPolicy(Qt::NoFocus);
  previewHint_ = emptyStateLabel(*preview_, {});
  previewHint_->setObjectName(QStringLiteral("jumpPreviewHint"));
  auto *split = new QSplitter(Qt::Horizontal, this);
  split->addWidget(matches_);
  split->addWidget(preview_);
  split->setStretchFactor(1, 1);
  split->setSizes({::neverd::limits::gui_config::kJumpDialogListWidth,
                   ::neverd::limits::gui_config::kJumpDialogWidth -
                       ::neverd::limits::gui_config::kJumpDialogListWidth});
  layout->addWidget(split, 1);
  auto *footer = new QHBoxLayout;
  target_ = new JumpTarget(windowIcon(), session_.bitness(), this);
  footer->addWidget(target_);
  hint_->setProperty("statusLine", true);
  hint_->setTextFormat(Qt::PlainText);
  hint_->setWordWrap(true);
  footer->addWidget(hint_, 1);
  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  footer->addWidget(buttons);
  layout->addLayout(footer);
  connect(buttons, &QDialogButtonBox::accepted, this, &JumpDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(matches_, &QListWidget::itemActivated, this, [this] { accept(); });
  auto *ok = buttons->button(QDialogButtonBox::Ok);
  ok->setText(tr("Jump"));
  ok->setEnabled(false);
  connect(matches_, &QListWidget::itemSelectionChanged, this, [this, ok] {
    ok->setEnabled(!destination().isEmpty());
    updatePreview();
  });
  debounce_.setSingleShot(true);
  debounce_.setInterval(::neverd::limits::gui::kJumpDialogSearchDebounceMs);
  connect(&debounce_, &QTimer::timeout, this, &JumpDialog::search);
  connect(input_, &QLineEdit::textChanged, this, [this, ok] {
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
    previewHint_->hide();
    hint_->clear();
    const bool empty = input_->text().trimmed().isEmpty();
    ok->setEnabled(!empty);
    if (empty)
      showRecent();
    else
      debounce_.start();
  });
  showRecent();
}

void JumpDialog::showRecent() {
  // Recent jumps while nothing is typed.
  for (const auto &text : QSettings().value(HistoryKey).toStringList()) {
    auto *item = new QListWidgetItem(rowIcon(QStringLiteral("palette_repeat")),
                                     text, matches_);
    item->setData(AddressRole, text);
  }
  hint_->setText(tr("Enter jumps to the expression; arrows choose a match."));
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
          const auto kind = row.value("kind").toString();
          const QString iconName = kind == QLatin1String("import")   ? "imports"
                                   : kind == QLatin1String("string") ? "strings"
                                   : kind == QLatin1String("data")
                                       ? "data_item"
                                       : "functions";
          auto *item = new QListWidgetItem(
              rowIcon(iconName), row.value("name").toString(), matches_);
          item->setData(SecondaryTextDelegate::SecondaryTextRole,
                        displayAddress(*address, digits));
          item->setData(AddressRole, hexAddress(*address));
        }
        namesPending_ = false;
        if (matches_->count())
          hint_->setText(
              tr("%n matches", "", int(payload.value("total").toInt())));
        updatePanes();
      },
      [this, serial](const QString &, const QString &message) {
        if (serial != serial_)
          return;
        namesPending_ = false;
        hint_->setText(message);
        updatePanes();
      });
}

QString JumpDialog::destination() const {
  const auto selected = matches_->selectedItems();
  return selected.isEmpty() ? input_->text().trimmed()
                            : selected.first()->data(AddressRole).toString();
}

void JumpDialog::updatePanes() {
  // A valid expression need not match a name. Wait for both answers
  // before reporting a miss, and give a lone preview the whole splitter.
  if (namesPending_)
    return;
  const bool rows = matches_->count() > 0;
  matches_->setVisible(rows);
  QString message;
  if (destination().isEmpty())
    message =
        rows ? tr("Press ↓ to preview a recent jump") : tr("No recent jumps");
  else if (unresolved_)
    message = rows && matches_->selectedItems().isEmpty()
                  ? tr("Press ↓ to preview a match")
                  : tr("No destination found");
  previewHint_->setText(message);
  previewHint_->setVisible(!message.isEmpty());
}

void JumpDialog::updatePreview() {
  const quint64 serial = ++previewSerial_;
  const QString text = destination();
  unresolved_ = false;
  previewHint_->hide();
  target_->setAddress(std::nullopt);
  if (text.isEmpty() || !session_.loaded()) {
    preview_->clear();
    updatePanes();
    return;
  }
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
        else
          preview_->clear();
        updatePanes();
      });
}

bool JumpDialog::eventFilter(QObject *object, QEvent *event) {
  if (object == input_ && event->type() == QEvent::KeyPress) {
    auto *key = static_cast<QKeyEvent *>(event);
    if (key->key() == Qt::Key_Down || key->key() == Qt::Key_Up) {
      const int count = matches_->count();
      if (!count)
        return true;
      int row = matches_->currentRow();
      row = key->key() == Qt::Key_Down ? std::min(count - 1, row + 1)
                                       : std::max(-1, row - 1);
      matches_->setCurrentRow(row);
      return true;
    }
  }
  return QDialog::eventFilter(object, event);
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
