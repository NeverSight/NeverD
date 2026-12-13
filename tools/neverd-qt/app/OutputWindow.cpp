#include "OutputWindow.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "Icons.h"
#include "KeepTranslated.h"
#include "Resolve.h"
#include "Session.h"
#include "Theme.h"

#include <QAction>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSettings>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextOption>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

namespace neverd::gui {
namespace {
constexpr char HistoryKey[] = "output/history";

// Command words of the workbench command line.
struct CommandWord {
  const char *word;
  const char *command;
};
constexpr CommandWord Commands[] = {
    {"g", "jump"},          {"jump", "jump"},
    {"x", "xrefs"},         {"xrefs", "xrefs"},
    {"n", "rename"},        {"rename", "rename"},
    {"c", "comment"},       {"comment", "comment"},
    {"d", "decompile"},     {"decompile", "decompile"},
    {"f", "find"},          {"find", "find"},
    {"analyze", "analyze"}, {"save", "save"},
    {"graph", "graph"},     {"hex", "hex"},
    {"strref", "strref"},   {"strrefs", "strref"},
    {"t", "types"},         {"types", "types"},
};

namespace config = ::neverd::limits::gui_config;

enum class Tone { Text, Command, Warning, Error };

QColor lineColor(Tone tone) {
  const auto &theme = Theme::instance();
  switch (tone) {
  case Tone::Command:
    return theme.chrome(QStringLiteral("RowIconNavigation"));
  case Tone::Warning:
    return theme.chrome(QStringLiteral("IconWarning"));
  case Tone::Error:
    return theme.chrome(QStringLiteral("IconError"));
  case Tone::Text:
    return theme.color(ColorRole::CodeDefault);
  }
  Q_UNREACHABLE();
}

// Only a command or a diagnostic needs metadata. A multi-line message keeps
// its color across theme changes but carries just one warning or error glyph.
struct LogLine final : QTextBlockUserData {
  LogLine(Tone tone, bool first) : tone(tone), first(first) {}
  Tone tone;
  bool first;
};

const LogLine *lineInfo(const QTextBlock &block) {
  return static_cast<const LogLine *>(block.userData());
}

// Paint severity in the margin, not in the document. Addresses and commands
// copied from Output stay verbatim; long lines scroll past a fixed marker.
class OutputLog final : public QPlainTextEdit {
public:
  explicit OutputLog(QWidget *parent) : QPlainTextEdit(parent) {
    gutter_->setObjectName(QStringLiteral("outputMarkers"));
    gutter_->installEventFilter(this);
    updateGutter();
    connect(this, &QPlainTextEdit::updateRequest, gutter_,
            [this] { gutter_->update(); });
  }

protected:
  void resizeEvent(QResizeEvent *event) override {
    QPlainTextEdit::resizeEvent(event);
    positionGutter();
  }

  void changeEvent(QEvent *event) override {
    QPlainTextEdit::changeEvent(event);
    if (event->type() == QEvent::LayoutDirectionChange)
      updateGutter();
  }

  bool eventFilter(QObject *object, QEvent *event) override {
    if (object != gutter_ || event->type() != QEvent::Paint)
      return QPlainTextEdit::eventFilter(object, event);
    QPainter painter(gutter_);
    painter.fillRect(gutter_->rect(), palette().base());
    for (auto block = firstVisibleBlock(); block.isValid();
         block = block.next()) {
      const int y = qRound(
          blockBoundingGeometry(block).translated(contentOffset()).top());
      if (y >= gutter_->height())
        break;
      const auto *info = lineInfo(block);
      if (!info || !info->first || info->tone == Tone::Command)
        continue;
      const auto glyph = icon(info->tone == Tone::Warning
                                  ? QStringLiteral("message_warning")
                                  : QStringLiteral("message_critical"));
      // A fallback face (for example CJK) can make this line taller than
      // the base code font. Center on the actual line, not the font metrics.
      const auto line = block.layout()->lineAt(0);
      const int size =
          std::min(config::kWorkbenchStyleSmallIconSize, qRound(line.height()));
      glyph.paint(&painter,
                  QRect((Gutter - size) / 2,
                        y + qRound(line.y() + (line.height() - size) / 2), size,
                        size));
    }
    return true;
  }

private:
  void updateGutter() {
    // Keep even Latin messages next to the markers in a mirrored layout.
    // Align the lines without changing the reading order of their contents.
    auto options = document()->defaultTextOption();
    options.setAlignment(isRightToLeft() ? Qt::AlignRight : Qt::AlignLeft);
    document()->setDefaultTextOption(options);
    // Viewport margins are physical sides. Mirroring the layout may move
    // the viewport without changing its size.
    setViewportMargins(isRightToLeft() ? 0 : Gutter, 0,
                       isRightToLeft() ? Gutter : 0, 0);
    positionGutter();
  }

  void positionGutter() {
    const auto area = viewport()->geometry();
    gutter_->setGeometry(isRightToLeft() ? area.right() + 1
                                         : area.left() - Gutter,
                         area.top(), Gutter, area.height());
  }

  static constexpr int Gutter =
      config::kWorkbenchStyleSmallIconSize + 2 * config::kOutputMarkerInset;
  QWidget *gutter_ = new QWidget(this);
};

void appendLine(QPlainTextEdit &log, const QString &text, Tone tone) {
  QTextCharFormat format;
  format.setForeground(lineColor(tone));
  auto *bar = log.verticalScrollBar();
  const bool atBottom = bar->value() >= bar->maximum() - 4;
  QTextCursor cursor(log.document());
  cursor.movePosition(QTextCursor::End);
  if (!log.document()->isEmpty())
    cursor.insertBlock();
  auto first = cursor;
  first.setKeepPositionOnInsert(true);
  cursor.insertText(text, format);
  if (tone != Tone::Text)
    for (auto block = first.block(); block.isValid(); block = block.next())
      block.setUserData(new LogLine(tone, block == first.block()));
  if (atBottom)
    bar->setValue(bar->maximum());
}
} // namespace

OutputWindow::OutputWindow(Session &session, QWidget *parent)
    : QWidget(parent), session_(session), log_(new OutputLog(this)),
      command_(new QLineEdit(this)), language_(new QToolButton(this)) {
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  log_->setObjectName(QStringLiteral("outputLog"));
  log_->setReadOnly(true);
  log_->setMaximumBlockCount(
      ::neverd::limits::gui::kOutputWindowMaximumLogLines);
  log_->setLineWrapMode(QPlainTextEdit::NoWrap);
  log_->setFrameShape(QFrame::NoFrame);
  log_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(log_, &QWidget::customContextMenuRequested, this, [this](QPoint at) {
    const std::unique_ptr<QMenu> menu(createLogMenu());
    menu->exec(log_->viewport()->mapToGlobal(at));
  });
  layout->addWidget(log_, 1);
  auto *row = new QHBoxLayout;
  row->setContentsMargins(config::kOutputCommandMargins);
  row->setSpacing(config::kOutputCommandSpacing);
  language_->setObjectName(QStringLiteral("outputHelp"));
  language_->setIcon(icon(QStringLiteral("palette")));
  language_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  language_->setText(QStringLiteral("NeverD"));
  language_->setAutoRaise(true);
  connect(language_, &QToolButton::clicked, this, &OutputWindow::printHelp);
  row->addWidget(language_);
  command_->setObjectName(QStringLiteral("outputCommand"));
  command_->installEventFilter(this);
  row->addWidget(command_, 1);
  auto *clear = new QToolButton(this);
  clear->setObjectName(QStringLiteral("outputClearButton"));
  clear->setIcon(rowIcon(QStringLiteral("output_clear")));
  clear->setAutoRaise(true);
  clear->setEnabled(false);
  connect(clear, &QToolButton::clicked, log_, &QPlainTextEdit::clear);
  connect(log_, &QPlainTextEdit::textChanged, clear,
          [this, clear] { clear->setEnabled(!log_->document()->isEmpty()); });
  row->addWidget(clear);
  keepTranslated(*this, [this, clear] {
    language_->setToolTip(tr("Show command help"));
    language_->setAccessibleName(language_->toolTip());
    command_->setPlaceholderText(tr("Expression or command (help)"));
    clear->setToolTip(tr("Clear output"));
    clear->setAccessibleName(clear->toolTip());
  });
  layout->addLayout(row);
  history_ = QSettings().value(HistoryKey).toStringList();
  historyIndex_ = int(history_.size());
  const auto applyTheme = [this] {
    log_->setFont(Theme::instance().codeFont());
    command_->setFont(Theme::instance().codeFont());
    // Lines already written keep the other theme's colors until recolored.
    if (static_cast<int>(Theme::instance().mode()) != coloredMode_)
      recolor();
  };
  applyTheme();
  connect(&Theme::instance(), &Theme::changed, this, applyTheme);
  connect(command_, &QLineEdit::returnPressed, this, [this] {
    const auto line = command_->text().trimmed();
    command_->clear();
    if (line.isEmpty())
      return;
    // Other workbenches add to the same history.
    history_ = QSettings().value(HistoryKey).toStringList();
    history_.removeAll(line);
    history_.append(line);
    while (history_.size() > ::neverd::limits::gui::kOutputWindowMaximumHistory)
      history_.removeFirst();
    historyIndex_ = int(history_.size());
    QSettings().setValue(HistoryKey, history_);
    run(line);
  });
}

QMenu *OutputWindow::createLogMenu() {
  auto *menu = new QMenu(this);
  QAction *copy = menu->addAction(icon(QStringLiteral("copy")), tr("&Copy"));
  copy->setObjectName(QStringLiteral("outputCopy"));
  copy->setShortcut(QKeySequence::Copy);
  copy->setShortcutVisibleInContextMenu(true);
  copy->setEnabled(log_->textCursor().hasSelection());
  connect(copy, &QAction::triggered, log_, &QPlainTextEdit::copy);
  QAction *all =
      menu->addAction(icon(QStringLiteral("select_all")), tr("Select &all"));
  all->setObjectName(QStringLiteral("outputSelectAll"));
  all->setShortcut(QKeySequence::SelectAll);
  all->setShortcutVisibleInContextMenu(true);
  connect(all, &QAction::triggered, log_, &QPlainTextEdit::selectAll);
  menu->addSeparator();
  // The same as the command line's clear.
  QAction *clear =
      menu->addAction(icon(QStringLiteral("output_clear")), tr("C&lear"));
  clear->setObjectName(QStringLiteral("outputClear"));
  clear->setEnabled(!log_->document()->isEmpty());
  connect(clear, &QAction::triggered, log_, &QPlainTextEdit::clear);
  return menu;
}

void OutputWindow::append(const QString &text, int level) {
  appendLine(*log_, text,
             level >= 2   ? Tone::Error
             : level == 1 ? Tone::Warning
                          : Tone::Text);
}

void OutputWindow::recolor() {
  coloredMode_ = static_cast<int>(Theme::instance().mode());
  QTextCursor cursor(log_->document());
  cursor.beginEditBlock();
  for (auto block = log_->document()->begin(); block.isValid();
       block = block.next()) {
    QTextCharFormat format;
    const auto *info = lineInfo(block);
    format.setForeground(lineColor(info ? info->tone : Tone::Text));
    cursor.setPosition(block.position());
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    cursor.mergeCharFormat(format);
  }
  cursor.endEditBlock();
}

void OutputWindow::run(const QString &line) {
  const QString trimmed = line.trimmed();
  if (trimmed.isEmpty())
    return;
  appendLine(*log_, QStringLiteral("> ") + trimmed, Tone::Command);
  execute(trimmed);
}

QWidget *OutputWindow::commandLine() const { return command_; }

void OutputWindow::focusCommandLine() {
  command_->setFocus(Qt::ShortcutFocusReason);
  command_->selectAll();
}

bool OutputWindow::eventFilter(QObject *object, QEvent *event) {
  if (object == command_ && event->type() == QEvent::KeyPress) {
    auto *key = static_cast<QKeyEvent *>(event);
    if (key->key() == Qt::Key_Up && !history_.isEmpty()) {
      historyIndex_ = std::max(0, historyIndex_ - 1);
      command_->setText(history_.value(historyIndex_));
      return true;
    }
    if (key->key() == Qt::Key_Down && !history_.isEmpty()) {
      historyIndex_ = std::min(int(history_.size()), historyIndex_ + 1);
      command_->setText(history_.value(historyIndex_));
      return true;
    }
  }
  return QWidget::eventFilter(object, event);
}

void OutputWindow::evaluate(
    const QString &text,
    std::function<void(std::optional<Address>, QString)> done) {
  resolveExpression(session_, this, text,
                    location_ ? location_() : std::optional<Address>(),
                    [done](std::optional<Address> value, const QString &error) {
                      done(value, error);
                    });
}

void OutputWindow::execute(const QString &line) {
  if (line == QLatin1String("help") || line == QLatin1String("?")) {
    printHelp();
    return;
  }
  if (line == QLatin1String("clear") || line == QLatin1String("cls")) {
    log_->clear();
    return;
  }
  const qsizetype space = line.indexOf(QLatin1Char(' '));
  const QString word = space < 0 ? line : line.left(space);
  const QString argument =
      space < 0 ? QString() : line.mid(space + 1).trimmed();
  for (const auto &entry : Commands) {
    if (word.compare(QLatin1String(entry.word), Qt::CaseInsensitive))
      continue;
    const QString command = QString::fromLatin1(entry.command);
    if (command == QLatin1String("jump")) {
      evaluate(argument, [this](std::optional<Address> value, QString error) {
        if (value)
          emit navigateRequested(*value);
        else
          append(error, 2);
      });
    } else {
      emit commandRequested(command, argument);
    }
    return;
  }
  // Anything else is an expression, printed like a calculator.
  evaluate(line, [this](std::optional<Address> value, QString error) {
    if (!value) {
      append(error, 2);
      return;
    }
    const Address v = *value;
    QString chars;
    for (int shift = 0; shift < 64; shift += 8) {
      const auto byte = static_cast<char>((v >> shift) & 0xff);
      if (!byte)
        break;
      chars.append(QChar::fromLatin1(byte).isPrint() ? QChar::fromLatin1(byte)
                                                     : QLatin1Char('.'));
    }
    append(QStringLiteral("%1h  %2  %3o  '%4'")
               .arg(displayAddress(v), QString::number(qint64(v)),
                    QString::number(v, 8), chars),
           0);
  });
}

void OutputWindow::printHelp() {
  append(tr("Commands:"), 0);
  append(tr("  g <expr>          jump to an address or name"), 0);
  append(tr("  x [expr]          list references to the current item or expr"),
         0);
  append(tr("  n <name>          rename the current function"), 0);
  append(tr("  c <text>          comment the current address"), 0);
  append(tr("  d [expr]          decompile the current or given function"), 0);
  append(tr("  f <hex|\"text\">    search the binary"), 0);
  append(tr("  strref [text]     list the instructions that refer to strings"),
         0);
  append(tr("  t [name]          show the local types, or the type named"), 0);
  append(tr("  graph, hex        show the graph or hex view"), 0);
  append(tr("  analyze, save     whole-program analysis, save comments"), 0);
  append(tr("  <expr>            evaluate: 0x10, 10h, #16, names, + - * / % & "
            "| ^ << >> ~"),
         0);
}

} // namespace neverd::gui
