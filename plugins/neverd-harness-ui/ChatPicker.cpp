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

#include <QAction>
#include <QApplication>
#include <QFile>
#include <QFontMetricsF>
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
#include <QTextDocument>
#include <QVBoxLayout>
#include <QWheelEvent>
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
  svg.replace("#FFFFFF", tint);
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
enum Role { Source = Qt::UserRole, Key, Shortcut, Detail, Identifier };
constexpr int VisibleRows = 7;
} // namespace

class ChatPicker::ChoiceRow final : public QStyledItemDelegate {
public:
  ChoiceRow(Colors color, QObject *parent)
      : QStyledItemDelegate(parent), Color(color) {}

  int KeyWidth = 0;

  QSize sizeHint(const QStyleOptionViewItem &option,
                 const QModelIndex &index) const override {
    const bool detail = !index.data(Identifier).toBool() &&
                        !index.data(Detail).toString().isEmpty();
    return {0,
            std::max(32, 12 + option.fontMetrics.height() * (detail ? 2 : 1))};
  }

  void paint(QPainter *p, const QStyleOptionViewItem &option,
             const QModelIndex &index) const override {
    const auto &area = option.rect;
    const bool enabled = option.state & QStyle::State_Enabled;
    const bool selected = enabled && (option.state & QStyle::State_Selected);
    const bool hovered = enabled && (option.state & QStyle::State_MouseOver);
    const bool contrast = Color.highContrast();
    const bool rtl = option.direction == Qt::RightToLeft;
    const auto title = index.data().toString();
    const auto key = index.data(Key).toString();
    const auto detail = index.data(Detail).toString();
    const auto binding = index.data(Shortcut).toString();
    const auto region = [&](int x, int y, int w, int h) {
      return QStyle::visualRect(
          option.direction, area,
          QRect(area.x() + x, area.y() + y, std::max(w, 0), h));
    };
    p->save();
    // The native viewport can start a grab with the window font. Paint
    // and measure with the row font, including at Retina scale.
    p->setFont(option.font);
    const auto font = p->fontMetrics();
    const QFontMetricsF metrics(p->font(), p->device());
    p->setClipRect(area);
    p->setRenderHint(QPainter::Antialiasing);
    if (selected || hovered) {
      const auto selection = Color("ListSelection");
      auto face = selected ? selection : Color("MenuSelection");
      if (hovered && !contrast)
        face = selected ? mix(selection, Color("ListSelectionText"), 0.04f)
                        : mix(Color("Menu"), selection, 0.56f);
      p->setPen(contrast
                    ? QPen(Color(selected ? "Focus" : "MenuSelectionBorder"))
                    : QPen(Qt::NoPen));
      p->setBrush(face);
      p->drawRoundedRect(QRectF(area).adjusted(0.5, 1, -0.5, -1), 7, 7);
      // The editor owns focus. Keep Enter's target distinct from a
      // different row under the pointer, even with identical HC outlines.
      if (selected) {
        p->setPen(Qt::NoPen);
        p->setBrush(Color(contrast ? "Focus" : "IconNavigation"));
        p->drawRoundedRect(region(3, (area.height() - 14) / 2, 2, 14), 1, 1);
      }
    }
    const bool identifier = index.data(Identifier).toBool();
    qvariant_cast<QIcon>(index.data(Qt::DecorationRole))
        .paint(p, region(identifier ? area.width() - 26 : 9,
                         (area.height() - 16) / 2, 16, 16));
    const auto primary = Color(!enabled   ? "DisabledText"
                               : selected ? "ListSelectionText"
                               : hovered  ? "MenuSelectionText"
                                          : "Text");
    const auto secondary =
        contrast && (selected || hovered) ? primary : Color("SecondaryText");
    const auto leading =
        Qt::AlignAbsolute | (rtl ? Qt::AlignRight : Qt::AlignLeft);
    const auto trailing =
        Qt::AlignAbsolute | (rtl ? Qt::AlignLeft : Qt::AlignRight);
    if (identifier) {
      // The wire ID takes priority. The family name is a search hint,
      // not part of the value. Reserve the trailing check on every row.
      const int width = std::max(0, area.width() - 44);
      const int hint =
          detail.isEmpty()
              ? 0
              : std::min(width * 2 / 5,
                         qCeil(metrics.horizontalAdvance(detail)) + 2);
      const int id = std::max(0, width - (hint ? hint + 12 : 0));
      p->setPen(primary);
      p->drawText(region(10, 0, id, area.height()),
                  Qt::AlignVCenter | leading | Qt::TextForceLeftToRight,
                  font.elidedText(title, Qt::ElideMiddle, id));
      p->setPen(secondary);
      p->drawText(region(10 + width - hint, 0, hint, area.height()),
                  Qt::AlignVCenter | trailing,
                  font.elidedText(detail, Qt::ElideMiddle, hint));
      p->restore();
      return;
    }
    // Align descriptions before reserving any shortcuts. Otherwise a
    // long chord shifts just that row's command column on a narrow card.
    constexpr int gap = 10;
    int x = 34, end = area.width() - 10;
    if (!key.isEmpty()) {
      const int width = std::min(KeyWidth, std::max(0, end - x - gap) * 2 / 5);
      p->setPen(selected || !enabled ? primary : secondary);
      p->drawText(region(x, 0, width, area.height()),
                  Qt::AlignVCenter | leading | Qt::TextForceLeftToRight,
                  font.elidedText(key, Qt::ElideRight, width));
      x += width + gap;
    }
    if (!binding.isEmpty()) {
      const int w = qCeil(metrics.horizontalAdvance(binding));
      const int label = std::min(qCeil(metrics.horizontalAdvance(title)),
                                 13 * font.averageCharWidth());
      if (end - x >= label + gap + w) {
        end -= w;
        p->setPen(selected ? primary : secondary);
        p->drawText(region(end, 0, w, area.height()),
                    Qt::AlignVCenter | trailing | Qt::TextForceLeftToRight,
                    binding);
        end -= gap;
      }
    }
    const int y = detail.isEmpty() ? (area.height() - font.height()) / 2 : 5;
    p->setPen(primary);
    p->drawText(region(x, y, end - x, font.height()),
                Qt::AlignVCenter | leading,
                font.elidedText(title, Qt::ElideRight, end - x));
    if (!detail.isEmpty()) {
      p->setPen(secondary);
      p->drawText(region(x, y + font.height() + 1, end - x, font.height()),
                  Qt::AlignVCenter | leading,
                  font.elidedText(detail, Qt::ElideRight, end - x));
    }
    p->restore();
  }

private:
  Colors Color;
};

namespace {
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
  Search->setProperty("neverdSearchField", true);
  layout->addWidget(Search);
  Rows = new QListWidget(this);
  Rows->setObjectName("NeverDHarnessChoices");
  Delegate = new ChoiceRow(Color, Rows);
  Rows->setItemDelegate(Delegate);
  Rows->setFrameShape(NoFrame);
  Rows->setSelectionMode(QAbstractItemView::SingleSelection);
  Rows->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
  Rows->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  Rows->setFocusPolicy(Qt::NoFocus);
  Rows->setMouseTracking(true);
  Rows->viewport()->setAttribute(Qt::WA_Hover);
  Rows->setCursor(Qt::PointingHandCursor);
  Rows->setSpacing(0);
  Rows->setMinimumSize(0, 0);
  Rows->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  layout->addWidget(Rows, 1);
  Empty = new QLabel(this);
  Empty->setObjectName("NeverDHarnessNoMatches");
  Empty->setTextFormat(Qt::PlainText);
  Empty->setAlignment(Qt::AlignCenter);
  Empty->setWordWrap(true);
  layout->addWidget(Empty);
  connect(Search, &QLineEdit::textChanged, this,
          [this](const QString &text) { filter(text); });
  connect(Rows, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
    if (item->flags() & Qt::ItemIsEnabled)
      accept(true);
  });
}

bool ChatPicker::isCommand(const QString &text) {
  return commandParts(text).hasMatch();
}

void ChatPicker::browse(Options options, const QString &hint,
                        const QString &query, const QString &emptyNotice) {
  if (!Field)
    Notice = options.isEmpty() ? emptyNotice : QString{};
  Entries = std::move(options);
  Inline = false;
  CommandSearch = false;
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

void ChatPicker::suggest(QLineEdit *field, Options options, const QString &hint,
                         const QString &notice, QAction *refresh) {
  Notice = notice;
  if (Field) {
    // A reply must not replace a search or redirect Enter when the user
    // has already moved to a local row. The server may reorder the IDs.
    const auto chosen = Navigated && Rows->currentItem()
                            ? Rows->currentItem()->text()
                            : QString{};
    Entries = std::move(options);
    filter(Search->text());
    if (!chosen.isEmpty()) {
      const auto found =
          Rows->findItems(chosen, Qt::MatchExactly | Qt::MatchCaseSensitive);
      if (!found.isEmpty()) {
        Rows->setCurrentItem(found.first());
        Navigated = true;
      }
    }
    return;
  }
  Field = field;
  Refresh = refresh;
  if (Refresh)
    Search->addAction(Refresh, QLineEdit::TrailingPosition);
  browse(std::move(options), hint);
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
  CommandSearch = true;
}

void ChatPicker::refreshCommands() {
  if (isHidden())
    return;
  if (Inline)
    complete();
  else if (CommandSearch) {
    Entries = Commands(false);
    filter(Search->text(), true);
  }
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
  CommandSearch = false;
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
    if (!entry.Icon.isEmpty())
      item->setIcon(chatIcon(
          entry.Icon, Color(entry.Enabled ? entry.Ink : "DisabledText")));
  }
}

void ChatPicker::filter(const QString &text, bool refresh) {
  // A model-options refresh must not redirect Enter while the user is
  // paging through "/". Retyping the same text is a new completion.
  QString chosen;
  if (Inline) {
    const int revision = Editor->document()->revision();
    refresh = revision == CompletionRevision;
    CompletionRevision = revision;
  }
  if (refresh && Navigated && Rows->currentItem())
    chosen = Rows->currentItem()->data(Key).toString();
  Rows->clear();
  QRegularExpressionMatch parts;
  if (Inline)
    parts = commandParts(text);
  else if (!Entries.isEmpty() && !Entries.first().Key.isEmpty()) {
    parts = commandParts(text);
    // Explicit command search also accepts "effort high" without a
    // slash. Keep ordinary multi-word searches as labels.
    if (!parts.hasMatch()) {
      const auto plain = commandParts("/" + text);
      if (plain.hasCaptured(2) &&
          std::any_of(Entries.cbegin(), Entries.cend(), [&](const Item &entry) {
            return !entry.Tokens.isEmpty() &&
                   entry.Key.compare(plain.captured(1), Qt::CaseInsensitive) ==
                       0;
          }))
        parts = plain;
    }
  }
  const auto term = parts.hasMatch() ? parts.captured(1) : text.trimmed();
  // Match the printed keycap as well as Qt's portable spelling. A prefix
  // such as Ctrl+S must not also match every Ctrl+Shift shortcut.
  auto chord = term.simplified().remove(' ').toLower();
#ifdef Q_OS_MACOS
  if (chord.startsWith("cmd+") || chord.startsWith("command+"))
    chord = "ctrl" + chord.mid(chord.indexOf('+'));
#endif
  Navigated = false;
  int preferred = -1;
  Delegate->KeyWidth = 0;
  const QFontMetricsF metrics(Rows->font(), Rows->viewport());
  Argument = parts.captured(2).trimmed();
  for (qsizetype i = 0; i < Entries.size(); ++i) {
    const auto &entry = Entries.at(i);
    if (!entry.Enabled && entry.DisabledReason.isEmpty())
      continue;
    const bool exact = entry.matchesKey(term);
    if (!entry.Tokens.isEmpty()) {
      if (!exact || !parts.hasCaptured(2) ||
          (!entry.Tokens.front().startsWith(Argument, Qt::CaseInsensitive) &&
           !entry.Tokens.contains(Argument, Qt::CaseInsensitive) &&
           entry.Title.compare(Argument, Qt::CaseInsensitive) != 0))
        continue;
    } else if (!Argument.isEmpty() && (!entry.Argument || !exact))
      continue;
    const auto binding =
        entry.Shortcut.isEmpty()
            ? QString{}
            : QKeySequence(entry.Shortcut).toString(QKeySequence::NativeText);
    if (!term.isEmpty() && !entry.Key.startsWith(term, Qt::CaseInsensitive) &&
        !entry.Alias.startsWith(term, Qt::CaseInsensitive) &&
        !entry.Title.contains(term, Qt::CaseInsensitive) &&
        !entry.Detail.contains(term, Qt::CaseInsensitive) &&
        entry.Shortcut.compare(chord, Qt::CaseInsensitive) != 0 &&
        binding.compare(chord, Qt::CaseInsensitive) != 0)
      continue;
    if (entry.Enabled &&
        (preferred < 0 || (!Navigated && exact && entry.Tokens.isEmpty())))
      preferred = Rows->count();
    auto *item = new QListWidgetItem(entry.Title, Rows);
    if (!entry.Enabled)
      item->setFlags(item->flags() &
                     ~(Qt::ItemIsEnabled | Qt::ItemIsSelectable));
    if (Field) {
      item->setData(Identifier, true);
      if (term.isEmpty() && entry.Title == Field->text().trimmed())
        preferred = Rows->count() - 1;
    }
    if (!entry.Icon.isEmpty())
      item->setIcon(chatIcon(
          entry.Icon, Color(entry.Enabled ? entry.Ink : "DisabledText")));
    item->setData(Source, i);
    QString description = entry.Title;
    if (!entry.Key.isEmpty()) {
      const auto key =
          entry.Tokens.isEmpty() ? "/" + entry.Key : entry.Tokens.front();
      item->setData(Key, key);
      if (entry.Enabled && !chosen.isEmpty() && key == chosen) {
        preferred = Rows->count() - 1;
        Navigated = true;
      }
      Delegate->KeyWidth = std::max(Delegate->KeyWidth,
                                    qCeil(metrics.horizontalAdvance(key)) + 2);
      description += QStringLiteral(" · \u2066") + key + QChar(0x2069);
    }
    if (!binding.isEmpty()) {
      item->setData(Shortcut, binding);
      description += QStringLiteral(" · \u2066") + binding + QChar(0x2069);
    }
    const auto &detail = entry.Enabled ? entry.Detail : entry.DisabledReason;
    item->setData(Detail, detail);
    if (!detail.isEmpty())
      description += '\n' + detail;
    item->setData(Qt::AccessibleDescriptionRole, description);
    item->setToolTip(
        description.toHtmlEscaped().prepend("<qt>").append("</qt>"));
  }
  Rows->setVisible(Rows->count());
  if (preferred >= 0)
    Rows->setCurrentRow(preferred);
  Empty->setVisible(!Rows->count() || !Notice.isEmpty());
  Empty->setText(Notice.isEmpty() ? QCoreApplication::translate(
                                        "WorkspaceSettings", "No matches")
                                  : Notice);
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
  // On narrow panels the trailing editor commands share the line with
  // the ID. Let the list borrow that room, never the host workspace.
  const int width =
      Field ? std::max(
                  Field->width(),
                  std::min(Field->parentWidget()->width(),
                           Search->fontMetrics().horizontalAdvance("m") * 32))
            : Anchor->width();
  const int note = Empty->isHidden()
                       ? 0
                       : Empty->heightForWidth(std::max(1, width - 12)) + 12;
  int wanted = field + 12 + note;
  for (int row = 0; row < std::min(VisibleRows, Rows->count()); ++row)
    wanted += Rows->sizeHintForRow(row);
  if (Field) {
    const auto top =
        Field->mapTo(parentWidget(),
                     QPoint(Field->isRightToLeft() ? Field->width() - width : 0,
                            Field->height() + 4));
    setGeometry(
        top.x(), top.y(), width,
        std::min(wanted, std::max(1, parentWidget()->height() - top.y())));
    return;
  }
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
  Notice.clear();
  if (Refresh)
    Search->removeAction(std::exchange(Refresh, nullptr));
  auto *field = std::exchange(Field, nullptr);
  if (focus) {
    QWidget *target = field ? static_cast<QWidget *>(field) : Editor;
    target->setFocus(Qt::ShortcutFocusReason);
  }
}

bool ChatPicker::blocksSubmission() const {
  // A reason-only match isn't an action and mustn't look sendable.
  return completing() && !Rows->currentItem();
}

void ChatPicker::accept(bool explicitChoice) {
  const auto *row = Rows->currentItem();
  if (!row || !(row->flags() & Qt::ItemIsEnabled))
    return;
  // A choice may replace this very list, e.g. /history or /copy.
  const auto item = Entries.at(row->data(Source).toInt());
  // Enter can commit a full slash command or a deliberate selection. It
  // must not turn an incidental first match (e.g. "/a") into an archive.
  if (Inline && !Navigated && !explicitChoice) {
    const auto term = commandParts(Editor->toPlainText()).captured(1);
    if (!item.matchesKey(term)) {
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
      const auto &entry = Entries.at(item->data(Source).toInt());
      if (!entry.Enabled)
        return true;
      if (!entry.Key.isEmpty()) {
        QString value = "/" + entry.Key;
        if (!entry.Tokens.isEmpty())
          value += " " + entry.Tokens.front();
        else if (!Argument.isEmpty())
          return true; // Never discard an already typed free-text argument.
        else if (entry.Argument ||
                 std::any_of(
                     Entries.cbegin(), Entries.cend(), [&](const Item &item) {
                       return !item.Tokens.isEmpty() && item.Key == entry.Key;
                     }))
          value += " ";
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
    const int step = next > Rows->currentRow() ? 1 : -1;
    next = std::clamp(next, 0, Rows->count() - 1);
    while (next >= 0 && next < Rows->count() &&
           !(Rows->item(next)->flags() & Qt::ItemIsEnabled))
      next += step;
    // Bumping into the boundary isn't confirmation of a partial command.
    if (next >= 0 && next < Rows->count() && next != Rows->currentRow()) {
      Navigated = true;
      Rows->setCurrentRow(next);
    }
  }
  return true;
}

bool ChatPicker::eventFilter(QObject *target, QEvent *event) {
  if (event->type() == QEvent::Hide &&
      (target == parentWidget() || target == Field)) {
    dismiss(false);
    return false;
  }
  if (event->type() == QEvent::MouseButtonPress) {
    auto *widget = qobject_cast<QWidget *>(target);
    if (widget && widget != this && !isAncestorOf(widget) &&
        !(Field && Field->isAncestorOf(widget)) &&
        !(Inline && (widget == Editor || Editor->isAncestorOf(widget))))
      dismiss(false);
  }
  if ((Field ? target == Field || target == Field->parentWidget() ||
                   target == parentWidget()
             : target == Anchor) &&
      (event->type() == QEvent::Move || event->type() == QEvent::Resize))
    place();
  if (event->type() == QEvent::Wheel && target == Rows->viewport()) {
    // One physical detent advances five of seven choices. Leave trackpad
    // pixels, horizontal motion and partial detents to the native list.
    const auto *wheel = static_cast<QWheelEvent *>(event);
    const int angle = wheel->angleDelta().y();
    if (!wheel->modifiers() && wheel->pixelDelta().isNull() &&
        !wheel->angleDelta().x() && angle && angle % 120 == 0) {
      auto *scroll = Rows->verticalScrollBar();
      const int step = std::clamp(scroll->pageStep() * 3 / 4, 1, 5);
      scroll->setValue(scroll->value() - step * (angle / 120));
      event->accept();
      return true;
    }
  }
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
