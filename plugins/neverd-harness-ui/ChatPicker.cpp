//===- ChatPicker.cpp - Local conversation actions -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep the active prompt, text selection and input method in a single editor.
//===----------------------------------------------------------------------===//
#include "ChatPicker.h"

#include "ChatShortcuts.h"

#include <QApplication>
#include <QFile>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QSvgRenderer>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace neverd::gui::pluginui {
QIcon chatIcon(const QString &name, const QColor &ink) {
  QFile file(":/neverd-harness-ui/icons/" + name + ".svg");
  if (!file.open(QIODevice::ReadOnly))
    return {};
  auto svg = file.readAll();
  const auto tint = ink.name().toLatin1();
  svg.replace("currentColor", tint);
  svg.replace("#C5C5C5", tint);
  QSvgRenderer renderer(svg);
  QIcon icon;
  for (const int scale : {1, 2}) {
    QPixmap pixels(16 * scale, 16 * scale);
    pixels.fill(Qt::transparent);
    pixels.setDevicePixelRatio(scale);
    QPainter painter(&pixels);
    renderer.render(&painter, QRectF(0, 0, 16, 16));
    painter.end();
    for (auto mode : {QIcon::Normal, QIcon::Active, QIcon::Selected})
      icon.addPixmap(pixels, mode);
  }
  return icon;
}

namespace {
enum Role { Source = Qt::UserRole, Key, Shortcut, Detail };
constexpr int VisibleRows = 7;

class ChoiceRow final : public QStyledItemDelegate {
public:
  ChoiceRow(Colors color, QObject *parent)
      : QStyledItemDelegate(parent), Color(color) {}

  QSize sizeHint(const QStyleOptionViewItem &option,
                 const QModelIndex &index) const override {
    const bool detail = !index.data(Detail).toString().isEmpty();
    return {0,
            std::max(32, 12 + option.fontMetrics.height() * (detail ? 2 : 1))};
  }

  void paint(QPainter *p, const QStyleOptionViewItem &option,
             const QModelIndex &index) const override {
    const auto &area = option.rect;
    const bool selected = option.state & QStyle::State_Selected;
    const bool hovered = option.state & QStyle::State_MouseOver;
    const auto title = index.data().toString();
    const auto key = index.data(Key).toString();
    const auto detail = index.data(Detail).toString();
    const auto binding = index.data(Shortcut).toString();
    const auto region = [&](int x, int y, int w, int h) {
      return QStyle::visualRect(
          option.direction, area,
          QRect(area.x() + x, area.y() + y, std::max(w, 0), h));
    };
    const auto &font = option.fontMetrics;
    p->save();
    p->setClipRect(area);
    p->setRenderHint(QPainter::Antialiasing);
    if (selected || hovered) {
      p->setPen(Color.highContrast() ? QPen(Color("Focus")) : QPen(Qt::NoPen));
      p->setBrush(Color(selected ? "ListSelection" : "MenuSelection"));
      p->drawRoundedRect(QRectF(area).adjusted(0.5, 1, -0.5, -1), 7, 7);
    }
    qvariant_cast<QIcon>(index.data(Qt::DecorationRole))
        .paint(p, region(9, (area.height() - 16) / 2, 16, 16));
    const auto primary = Color(selected ? "ListSelectionText" : "Text");
    const auto secondary =
        Color(selected && Color.highContrast() ? "ListSelectionText"
                                               : "SecondaryText");
    int x = 34, end = area.width() - 10;
    if (!binding.isEmpty()) {
      const int w = font.horizontalAdvance(binding);
      if (end - w - x > 13 * font.averageCharWidth()) {
        end -= w;
        p->setPen(secondary);
        p->drawText(region(end, 0, w, area.height()),
                    Qt::AlignVCenter | Qt::AlignTrailing |
                        Qt::TextForceLeftToRight,
                    binding);
        end -= 10;
      }
    }
    if (!key.isEmpty()) {
      const int w =
          std::min((end - x) / 2, font.horizontalAdvance("/progress") + 5);
      p->setPen(secondary);
      p->drawText(region(x, 0, w, area.height()),
                  Qt::AlignVCenter | Qt::AlignLeading,
                  font.elidedText(QChar(0x2066) + ("/" + key) + QChar(0x2069),
                                  Qt::ElideRight, w));
      x += w + 7;
    }
    const int y = detail.isEmpty() ? (area.height() - font.height()) / 2 : 5;
    p->setPen(primary);
    p->drawText(region(x, y, end - x, font.height()),
                Qt::AlignVCenter | Qt::AlignLeading,
                font.elidedText(title, Qt::ElideRight, end - x));
    if (!detail.isEmpty()) {
      p->setPen(secondary);
      p->drawText(region(x, y + font.height() + 1, end - x, font.height()),
                  Qt::AlignVCenter | Qt::AlignLeading,
                  font.elidedText(detail, Qt::ElideRight, end - x));
    }
    p->restore();
  }

private:
  Colors Color;
};

QRegularExpressionMatch commandParts(const QString &text) {
  // Do not intercept an absolute path, a quote, or a pasted code fragment.
  static const QRegularExpression start(QStringLiteral(
      R"(^[ \t]*[/／]([\p{L}\p{N}_-]*)(?:[ \t]+([^\r\n]*))?\z)"));
  return start.match(text);
}
} // namespace

ChatPicker::ChatPicker(const AppearanceContext *appearance,
                       QPlainTextEdit *editor, QWidget *anchor, QWidget *parent)
    : QFrame(parent), Color(appearance), Editor(editor), Anchor(anchor) {
  setObjectName("NeverDHarnessPicker");
  hide();
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(6, 6, 6, 6);
  layout->setSpacing(4);
  Search = new QLineEdit(this);
  Search->setObjectName("NeverDHarnessFilter");
  layout->addWidget(Search);
  Rows = new QListWidget(this);
  Rows->setObjectName("NeverDHarnessChoices");
  Rows->setItemDelegate(new ChoiceRow(Color, Rows));
  Rows->setFrameShape(NoFrame);
  Rows->setSelectionMode(QAbstractItemView::SingleSelection);
  Rows->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
  Rows->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  Rows->setFocusPolicy(Qt::NoFocus);
  Rows->setMouseTracking(true);
  Rows->setCursor(Qt::PointingHandCursor);
  Rows->setSpacing(0);
  Rows->setMinimumSize(0, 0);
  Rows->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  layout->addWidget(Rows, 1);
  Empty = new QLabel(this);
  Empty->setObjectName("NeverDHarnessNoMatches");
  Empty->setAlignment(Qt::AlignCenter);
  layout->addWidget(Empty);
  connect(Search, &QLineEdit::textChanged, this, &ChatPicker::filter);
  connect(Rows, &QListWidget::itemClicked, this, [this] { accept(true); });
}

bool ChatPicker::isCommand(const QString &text) {
  return commandParts(text).hasMatch();
}

void ChatPicker::browse(Options options, const QString &hint,
                        const QString &query) {
  Entries = std::move(options);
  Inline = false;
  Composing = false;
  Search->show();
  Search->setPlaceholderText(hint);
  Search->setAccessibleName(hint);
  Rows->setAccessibleName(hint);
  {
    const QSignalBlocker block(Search);
    Search->setText(query);
  }
  filter(query);
  Search->setFocus(Qt::ShortcutFocusReason);
  Search->selectAll();
}

void ChatPicker::bind(ChatShortcuts &keys, Provider commands) {
  Commands = std::move(commands);
  // The same action supplies the shortcut, the palette and slash completion.
  // Re-evaluate its availability when invoked, not at panel creation.
  for (const auto &action : Commands(false)) {
    if (action.Shortcut.isEmpty())
      continue;
    keys.bind(parentWidget(), QKeySequence(action.Shortcut),
              [this, key = action.Key] {
                for (const auto &item : Commands(false)) {
                  if (item.Key == key && item.Enabled) {
                    dismiss();
                    item.Choose({});
                    return;
                  }
                }
              });
  }
}

void ChatPicker::openCommands() {
  browse(Commands(false),
         QCoreApplication::translate("ChatComposer", "Search commands"));
}

bool ChatPicker::complete() {
  const auto text = Editor->toPlainText();
  if (!isCommand(text)) {
    if (completing())
      dismiss(false);
    return false;
  }
  if (!Inline)
    Composing = false;
  Entries = Commands(true);
  Inline = true;
  Search->hide();
  Rows->setAccessibleName(
      QCoreApplication::translate("ChatComposer", "Search commands"));
  filter(text);
  return true;
}

void ChatPicker::refreshIcons() {
  for (int row = 0; row < Rows->count(); ++row) {
    auto *item = Rows->item(row);
    const auto &entry = Entries.at(item->data(Source).toInt());
    item->setIcon(chatIcon(entry.Icon, Color(entry.Ink)));
  }
}

void ChatPicker::filter(const QString &text) {
  Rows->clear();
  const auto parts =
      (Inline || (!Entries.isEmpty() && !Entries.first().Key.isEmpty()))
          ? commandParts(text)
          : QRegularExpressionMatch{};
  const auto term = parts.hasMatch() ? parts.captured(1) : text.trimmed();
  // Match the printed keycap as well as Qt's portable spelling. A prefix
  // such as Ctrl+S must not also match every Ctrl+Shift shortcut.
  auto chord = term.simplified().remove(' ').toLower();
#ifdef Q_OS_MACOS
  if (chord.startsWith("cmd+") || chord.startsWith("command+"))
    chord = "ctrl" + chord.mid(chord.indexOf('+'));
#endif
  Navigated = false;
  int preferred = 0;
  const bool withArgument = !parts.captured(2).trimmed().isEmpty();
  Argument = parts.captured(2).trimmed();
  for (qsizetype i = 0; i < Entries.size(); ++i) {
    const auto &entry = Entries.at(i);
    if (!entry.Enabled)
      continue;
    if (withArgument &&
        (!entry.Argument || entry.Key.compare(term, Qt::CaseInsensitive) != 0))
      continue;
    const auto binding =
        entry.Shortcut.isEmpty()
            ? QString{}
            : QKeySequence(entry.Shortcut).toString(QKeySequence::NativeText);
    if (!term.isEmpty() && !entry.Key.startsWith(term, Qt::CaseInsensitive) &&
        !entry.Title.contains(term, Qt::CaseInsensitive) &&
        !entry.Detail.contains(term, Qt::CaseInsensitive) &&
        entry.Shortcut.compare(chord, Qt::CaseInsensitive) != 0 &&
        binding.compare(chord, Qt::CaseInsensitive) != 0)
      continue;
    if (!entry.Key.isEmpty() &&
        entry.Key.compare(term, Qt::CaseInsensitive) == 0)
      preferred = Rows->count();
    auto *item = new QListWidgetItem(chatIcon(entry.Icon, Color(entry.Ink)),
                                     entry.Title, Rows);
    item->setData(Source, i);
    item->setData(Key, entry.Key);
    if (!binding.isEmpty())
      item->setData(Shortcut, binding);
    item->setData(Detail, entry.Detail);
    const auto description = entry.Detail.isEmpty()
                                 ? entry.Title
                                 : entry.Title + "\n" + entry.Detail;
    item->setData(Qt::AccessibleDescriptionRole, description);
    item->setToolTip(
        description.toHtmlEscaped().prepend("<qt>").append("</qt>"));
  }
  Rows->setVisible(Rows->count());
  if (Rows->count())
    Rows->setCurrentRow(preferred);
  Empty->setVisible(!Rows->count());
  Empty->setText(
      QCoreApplication::translate("WorkspaceSettings", "No matches"));
  place();
  if (isHidden()) {
    qApp->installEventFilter(this);
    show();
    raise();
  }
}

void ChatPicker::place() {
  const int field = Search->isHidden()
                        ? 0
                        : Search->sizeHint().height() + layout()->spacing();
  int wanted = field + 12;
  for (int row = 0; row < std::min(VisibleRows, Rows->count()); ++row)
    wanted += Rows->sizeHintForRow(row);
  if (!Rows->count())
    wanted += fontMetrics().height() + 16;
  // Prefer an unobscured composer. A nearly full-height draft can leave
  // less than a single choice above it; keep the bottom toolbar reachable.
  const int bottom = std::clamp(
      Anchor->y() - 6, std::min(parentWidget()->height() - 58, field + 112),
      parentWidget()->height() - 46);
  int height = std::min(wanted, std::max(1, bottom - 2));
  if (height < wanted && Rows->count()) {
    int content = field + 12;
    for (int row = 0; row < Rows->count(); ++row) {
      const auto line = Rows->sizeHintForRow(row);
      if (content + line > height)
        break;
      content += line;
    }
    if (content > field + 12)
      height = content;
  }
  setGeometry(Anchor->x(), bottom - height, Anchor->width(), height);
}

void ChatPicker::dismiss(bool focus) {
  if (isHidden())
    return;
  qApp->removeEventFilter(this);
  hide();
  Entries.clear();
  Rows->clear();
  if (focus)
    Editor->setFocus(Qt::ShortcutFocusReason);
}

void ChatPicker::accept(bool explicitChoice) {
  const auto *row = Rows->currentItem();
  if (!row)
    return;
  // A choice may replace this very list, e.g. /history or /copy.
  const auto item = Entries.at(row->data(Source).toInt());
  // Enter can commit a full slash command or a deliberate selection. It
  // must not turn an incidental first match (e.g. "/a") into an archive.
  if (Inline && !Navigated && !explicitChoice) {
    const auto term = commandParts(Editor->toPlainText()).captured(1);
    if (item.Key.compare(term, Qt::CaseInsensitive) != 0) {
      if (!term.isEmpty()) {
        Editor->setPlainText("/" + item.Key);
        Editor->moveCursor(QTextCursor::End);
      }
      return;
    }
  }
  const auto argument = Argument;
  const bool clear = Inline;
  dismiss();
  if (clear)
    Editor->clear();
  item.Choose(argument);
}

bool ChatPicker::navigate(QKeyEvent *key) {
  if (key->modifiers() & ~Qt::KeypadModifier)
    return false;
  int next = Rows->currentRow();
  const int page =
      std::max(1, Rows->height() / std::max(1, Rows->sizeHintForRow(0)));
  switch (key->key()) {
  case Qt::Key_PageDown:
    next += page;
    break;
  case Qt::Key_PageUp:
    next -= page;
    break;
  case Qt::Key_Down:
    ++next;
    break;
  case Qt::Key_Up:
    --next;
    break;
  case Qt::Key_Return:
  case Qt::Key_Enter:
    if (!key->isAutoRepeat())
      accept();
    return true;
  case Qt::Key_Escape:
    dismiss();
    return true;
  case Qt::Key_Tab:
    if (const auto *item = Rows->currentItem()) {
      const auto command = item->data(Key).toString();
      if (!command.isEmpty()) {
        const auto value = "/" + command;
        if (Inline) {
          Editor->setPlainText(value);
          Editor->moveCursor(QTextCursor::End);
        } else {
          Search->setText(value);
        }
      } else {
        accept();
      }
    }
    return true;
  default:
    return false;
  }
  if (Rows->count()) {
    Navigated = true;
    Rows->setCurrentRow(std::clamp(next, 0, Rows->count() - 1));
  }
  return true;
}

bool ChatPicker::eventFilter(QObject *target, QEvent *event) {
  if (event->type() == QEvent::Hide && target == parentWidget()) {
    dismiss(false);
    return false;
  }
  if (event->type() == QEvent::MouseButtonPress) {
    auto *widget = qobject_cast<QWidget *>(target);
    if (widget && widget != this && !isAncestorOf(widget) &&
        !(Inline && (widget == Editor || Editor->isAncestorOf(widget))))
      dismiss(false);
  }
  if (target == Anchor &&
      (event->type() == QEvent::Move || event->type() == QEvent::Resize))
    place();
  if (target != (Inline ? static_cast<QWidget *>(Editor) : Search))
    return false;
  if (event->type() == QEvent::InputMethod)
    Composing =
        !static_cast<QInputMethodEvent *>(event)->preeditString().isEmpty();
  if (Composing)
    return false;
  if (event->type() == QEvent::ShortcutOverride) {
    auto *key = static_cast<QKeyEvent *>(event);
    if (key->key() == Qt::Key_Escape) {
      key->accept();
      return true;
    }
  }
  if (event->type() == QEvent::KeyPress)
    return navigate(static_cast<QKeyEvent *>(event));
  return false;
}

void ChatPicker::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(Color(Color.highContrast() ? "Text" : "InputBorder"));
  p.setBrush(Color("Menu"));
  p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 12, 12);
}

} // namespace neverd::gui::pluginui
