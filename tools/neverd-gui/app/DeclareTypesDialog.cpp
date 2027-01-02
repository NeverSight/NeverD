#include "DeclareTypesDialog.h"

#include "FlowLayout.h"
#include "Icons.h"
#include "SecondaryTextDelegate.h"
#include "ShortcutHint.h"
#include "Theme.h"
#include "TypeSourceHighlighter.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTextBlock>
#include <QTextEdit>
#include <QVBoxLayout>
#include <limits>

namespace neverd::gui {
namespace {

/// The languages declarations are read in, by the engine's names.  C/C++
/// reads as C, the language the Local Types window shows it in, so that a
/// type declared lays out as the source it is shown as; C++'s references
/// and bases are refused clearly.
struct DeclarationLanguage {
  const char *id;
  const char *title;
  const char *example;
};
constexpr DeclarationLanguage Languages[] = {
    {"c", "C/C++", "struct Point {\n    int x;\n    int y;\n};"},
    {"rust", "Rust", "struct Point {\n    x: i32,\n    y: i32,\n}"},
    {"go", "Go", "type Point struct {\n    X int32\n    Y int32\n}"}};

constexpr int LineRole = Qt::UserRole;
constexpr int ColumnRole = Qt::UserRole + 1;

// Open with room for a declaration, but let a smaller window use the
// editor's scroll bars rather than imposing that width on the dialog.
class DeclarationArea final : public QWidget {
public:
  using QWidget::QWidget;
  QSize sizeHint() const override { return {560, 300}; }
};

// The style can measure a wrapped row before deducting the icon and
// padding. Check the text area the style will actually paint, or the
// final line can end in an ellipsis even with the entire row visible.
class ProblemDelegate final : public QStyledItemDelegate {
public:
  using QStyledItemDelegate::QStyledItemDelegate;

  QSize sizeHint(const QStyleOptionViewItem &option,
                 const QModelIndex &index) const override {
    auto size = QStyledItemDelegate::sizeHint(option, index);
    if (option.rect.width() <= 0)
      return size;
    auto item = option;
    initStyleOption(&item, index);
    item.rect.setHeight(size.height());
    const auto text = cellTextRect(item, *item.widget);
    const int needed =
        item.fontMetrics.boundingRect(text, Qt::TextWordWrap, item.text)
            .height();
    size.rheight() += qMax(0, needed - text.height());
    return size;
  }
};

// A diagnostic can wrap to several lines at the resize limit. Ask the
// same delegate that paints it for its height at this width, before a
// scrollbar takes space from the text. Longer lists still scroll.
class DeclarationProblems final : public QListWidget {
public:
  using QListWidget::QListWidget;

  bool hasHeightForWidth() const override { return true; }
  int heightForWidth(int width) const override {
    QStyleOptionViewItem option;
    initViewItemOption(&option);
    option.features |= QStyleOptionViewItem::WrapText;
    const int frame = 2 * frameWidth();
    option.rect = QRect(0, 0, width - frame, maximumHeight());
    int height = frame;
    for (int row = 0; row < count() && height < maximumHeight(); ++row) {
      const auto index = model()->index(row, 0);
      height += itemDelegateForIndex(index)->sizeHint(option, index).height();
    }
    return qMin(height, maximumHeight());
  }
};

} // namespace

DeclareTypesDialog::DeclareTypesDialog(const QString &language,
                                       const QString &source, Submit submit,
                                       QWidget *parent)
    : WrappingDialog(parent), submit_(std::move(submit)) {
  setWindowTitle(tr("Declare types"));
  setWindowIcon(icon(QStringLiteral("local_types")));
  setSizeGripEnabled(true);
  auto *layout = new QVBoxLayout(this);

  auto *top = new FlowLayout;
  auto *hint = new QLabel(
      tr("Declare structures, unions, enumerations and typedefs. A type "
         "named as one of the program's replaces it."),
      this);
  hint->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  hint->setWordWrap(true);
  hint->setProperty("statusLine", true);
  language_ = new QComboBox(this);
  language_->setObjectName(QStringLiteral("declareLanguage"));
  for (const auto &entry : Languages)
    language_->addItem(QString::fromLatin1(entry.title),
                       QString::fromLatin1(entry.id));
  // C++ opens as C/C++ too.
  language_->setCurrentIndex(std::max(
      language_->findData(language == QLatin1String("cpp") ? QStringLiteral("c")
                                                           : language),
      0));
  top->addWidget(language_);
  top->addWidget(hint);
  layout->addLayout(top);

  // Share the editor's space with diagnostics instead of growing the window
  // and moving the buttons each time a declaration needs a correction.
  auto *area = new DeclarationArea(this);
  auto *body = new QVBoxLayout(area);
  body->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(area, 1);
  editor_ = new QPlainTextEdit(area);
  editor_->setLayoutDirection(Qt::LeftToRight);
  editor_->setObjectName(QStringLiteral("declareEditor"));
  editor_->setLineWrapMode(QPlainTextEdit::NoWrap);
  body->addWidget(editor_, 1);

  problems_ = new DeclarationProblems(area);
  problems_->setItemDelegate(new ProblemDelegate(problems_));
  problems_->setProperty("readPanel", true);
  const int side = style()->pixelMetric(QStyle::PM_SmallIconSize);
  problems_->setIconSize(QSize(side, side));
  problems_->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
  problems_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  problems_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  problems_->setWordWrap(true);
  problems_->setTextElideMode(Qt::ElideNone);
  problems_->setResizeMode(QListView::Adjust);
  problems_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  problems_->setObjectName(QStringLiteral("declareProblems"));
  problems_->setMaximumHeight(120);
  problems_->hide();
  body->addWidget(problems_);

  const auto updateFont = [this, area, body] {
    editor_->setFont(Theme::instance().codeFont());
    editor_->setTabStopDistance(
        4 * editor_->fontMetrics().horizontalAdvance(QLatin1Char(' ')));
    // Leave the four example lines and room for a diagnostic even at the
    // resize limit. The editor can use both spaces until an answer arrives.
    area->setMinimumHeight(editor_->minimumSizeHint().height() +
                           4 * editor_->fontMetrics().lineSpacing() +
                           body->spacing() + problems_->maximumHeight());
  };
  updateFont();
  editor_->setPlainText(source);
  highlighter_ = new TypeSourceHighlighter(editor_->document());

  auto *footer = new FlowLayout;
  auto *position = new QLabel(this);
  position->setObjectName(QStringLiteral("declarePosition"));
  position->setProperty("statusLine", true);
  // Keep the wrap point independent of the number of digits at the caret.
  const int last = std::numeric_limits<int>::max();
  position->setMinimumWidth(position->fontMetrics().horizontalAdvance(
      tr("Line %1, column %2").arg(last).arg(last)));
  const auto updatePosition = [this, position] {
    const auto cursor = editor_->textCursor();
    position->setText(tr("Line %1, column %2")
                          .arg(cursor.blockNumber() + 1)
                          .arg(cursor.positionInBlock() + 1));
  };
  connect(editor_, &QPlainTextEdit::cursorPositionChanged, this,
          updatePosition);
  updatePosition();
  footer->addWidget(position);

  auto *buttons = new QDialogButtonBox(this);
  declare_ = buttons->addButton(tr("Declare"), QDialogButtonBox::AcceptRole);
  declare_->setObjectName(QStringLiteral("declare"));
  const QKeySequence declareKey(Qt::CTRL | Qt::Key_Return);
  declare_->setToolTip(tr("Read the declarations (%1)")
                           .arg(declareKey.toString(QKeySequence::NativeText)));
  setShortcutHint(*declare_, declareKey);
  buttons->addButton(QDialogButtonBox::Cancel);
  buttons->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
  footer->addWidget(buttons);
  footer->setAlignment(buttons, Qt::AlignTrailing);
  layout->addLayout(footer);

  // Return writes a line break in the editor; Ctrl+Return declares.
  for (const auto &key : {declareKey, QKeySequence(Qt::CTRL | Qt::Key_Enter)}) {
    auto *shortcut = new QShortcut(key, this);
    shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(shortcut, &QShortcut::activated, this,
            &DeclareTypesDialog::declare);
  }
  const auto edited = [this] {
    declare_->setEnabled(!waiting_ && !editor_->document()->isEmpty());
    if (problems_->count()) {
      problems_->clear();
      problems_->hide();
      editor_->setExtraSelections({});
      editor_->setAccessibleDescription({});
    }
  };
  const auto changeLanguage = [this, edited] {
    editor_->setPlaceholderText(
        QString::fromLatin1(Languages[language_->currentIndex()].example));
    highlighter_->setLanguage(this->language());
    edited();
  };
  connect(editor_, &QPlainTextEdit::textChanged, this, edited);
  connect(language_, &QComboBox::currentIndexChanged, this, changeLanguage);
  changeLanguage();
  connect(buttons, &QDialogButtonBox::accepted, this,
          &DeclareTypesDialog::declare);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  const auto markLine = [this](const QTextCursor &cursor) {
    QTextEdit::ExtraSelection mark;
    mark.cursor = cursor;
    auto tint = Theme::instance().color(ColorRole::FitOutside);
    tint.setAlphaF(0.12);
    mark.format.setBackground(tint);
    mark.format.setProperty(QTextFormat::FullWidthSelection, true);
    editor_->setExtraSelections({mark});
  };
  const auto recolor = [this, updateFont, markLine] {
    // A change of theme is not an edit. Keep both the diagnostic and
    // the reader's caret even when they've moved to different lines.
    const QSignalBlocker quiet(editor_);
    updateFont();
    highlighter_->rehighlight();
    const auto marks = editor_->extraSelections();
    if (!marks.isEmpty())
      markLine(marks.first().cursor);
  };
  connect(&Theme::instance(), &Theme::changed, this, recolor);
  connect(problems_, &QListWidget::itemActivated, this,
          [this, markLine](QListWidgetItem *item) {
            const int line = item->data(LineRole).toInt();
            const int column = item->data(ColumnRole).toInt();
            editor_->setExtraSelections({});
            editor_->setAccessibleDescription(item->text());
            editor_->setFocus();
            if (line <= 0)
              return;
            const QTextBlock block =
                editor_->document()->findBlockByNumber(line - 1);
            if (!block.isValid())
              return;
            QTextCursor cursor(block);
            cursor.movePosition(QTextCursor::NextCharacter,
                                QTextCursor::MoveAnchor,
                                std::max(column - 1, 0));
            editor_->setTextCursor(cursor);
            markLine(cursor);
          });
  editor_->setFocus();
}

QString DeclareTypesDialog::language() const {
  return language_->currentData().toString();
}

QString DeclareTypesDialog::source() const { return editor_->toPlainText(); }

void DeclareTypesDialog::setTypeNames(const QSet<QString> &names) {
  highlighter_->setTypeNames(names);
}

void DeclareTypesDialog::reject() {
  if (!waiting_)
    QDialog::reject();
}

void DeclareTypesDialog::declare() {
  if (waiting_ || !submit_ || editor_->document()->isEmpty())
    return;
  waiting_ = true;
  editor_->setReadOnly(true);
  language_->setEnabled(false);
  declare_->setEnabled(false);
  QPointer<DeclareTypesDialog> self(this);
  submit_(language(), source(), [this, self](const QJsonObject &reply) {
    if (!self)
      return;
    waiting_ = false;
    editor_->setReadOnly(false);
    language_->setEnabled(true);
    declare_->setEnabled(true);
    const QJsonArray problems = reply.value("problems").toArray();
    if (!problems.isEmpty() || reply.contains("error")) {
      showProblems(reply.contains("error")
                       ? QJsonArray{QJsonObject{
                             {"line", 0},
                             {"column", 0},
                             {"message", reply.value("error").toString()}}}
                       : problems);
      return;
    }
    declared_.clear();
    for (const QJsonValue &name : reply.value("types").toArray())
      declared_.append(name.toString());
    accept();
  });
}

void DeclareTypesDialog::showProblems(const QJsonArray &problems) {
  problems_->clear();
  for (const QJsonValue &value : problems) {
    const QJsonObject problem = value.toObject();
    const int line = problem.value("line").toInt();
    const int column = problem.value("column").toInt();
    auto *item =
        new QListWidgetItem(line ? tr("Line %1, column %2: %3")
                                       .arg(line)
                                       .arg(column)
                                       .arg(problem.value("message").toString())
                                 : problem.value("message").toString(),
                            problems_);
    item->setData(LineRole, line);
    item->setData(ColumnRole, column);
    item->setIcon(icon(QStringLiteral("message_critical")));
  }
  problems_->setVisible(problems_->count() > 0);
  if (problems_->count()) {
    problems_->setCurrentRow(0);
    emit problems_->itemActivated(problems_->currentItem());
  }
}

} // namespace neverd::gui
