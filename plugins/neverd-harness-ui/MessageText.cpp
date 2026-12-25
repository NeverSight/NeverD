//===- MessageText.cpp - Selectable Harness replies ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Code captions and copy controls follow the renderer's actual frame bounds;
/// neither the preview nor the clipboard parses the Markdown a second time.
//===----------------------------------------------------------------------===//
#include "MessageText.h"

#include <QAbstractTextDocumentLayout>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QFontDatabase>
#include <QFontInfo>
#include <QMenu>
#include <QPainter>
#include <QScrollBar>
#include <QToolButton>
#include <QWheelEvent>
#include <algorithm>
#include <utility>

namespace neverd::gui::pluginui {
namespace {
QString copyCodeLabel() {
  return QCoreApplication::translate("MarkdownView", "Copy code");
}
} // namespace

MessageText::MessageText(const AppearanceContext *appearance, QWidget *parent)
    : QTextBrowser(parent), Appearance(appearance), Color(appearance) {
  setObjectName("NeverDHarnessMessageText");
  setOpenLinks(false);
  setFrameShape(NoFrame);
  setDocument(&Renderer.textDocument());
  viewport()->setAutoFillBackground(false);
  setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  Layout.setSingleShot(true);
  connect(&Layout, &QTimer::timeout, this, &MessageText::layoutPanels);
  connect(document()->documentLayout(),
          &QAbstractTextDocumentLayout::documentSizeChanged, this,
          [this](const QSizeF &size) {
            fitHeight(size.height());
            Layout.start(0);
          });
  connect(horizontalScrollBar(), &QScrollBar::rangeChanged, this,
          [this](int, int) { fitHeight(document()->size().height()); });
  connect(horizontalScrollBar(), &QScrollBar::valueChanged, this,
          [this] { positionButtons(); });
}

void MessageText::wheelEvent(QWheelEvent *event) {
  if (event->angleDelta().x() || event->pixelDelta().x() ||
      event->modifiers().testFlag(Qt::ShiftModifier))
    QTextBrowser::wheelEvent(event);
  else
    event->ignore();
}

void MessageText::fitHeight(qreal height) {
  const int horizontal = horizontalScrollBar()->maximum() > 0
                             ? horizontalScrollBar()->sizeHint().height()
                             : 0;
  const int needed =
      std::max(fontMetrics().height(), qCeil(height)) + horizontal;
  if (minimumHeight() != needed)
    setFixedHeight(needed);
}

void MessageText::render(const QString &text, int zoom, bool growing) {
  const auto previous = textCursor();
  const auto first = previous.anchor();
  const auto last = previous.position();
  // Use the same code ink and light-theme keyword adjustment as
  // Theme.readingPalette in the standalone Harness.
  const bool hc = Color.highContrast();
  const bool dark = Color.dark() && !hc;
  const auto ink = Color("CodeDefault");
  const auto foreground = Color.foreground();
  const auto prose = dark ? mix(ink, Color("TabActiveText"), 0.48f) : ink;
  const auto token = [&](const char *name) {
    return mix(Color(name), foreground, hc ? 0.34f : dark ? 0.13f : 0.17f);
  };
  const auto keyword = token("CodeKeyword");
  const auto constant = token("CodeConstant");
  const QVariantMap syntax{
      {"inlineCode", hc ? constant : mix(constant, ink, dark ? 0.36f : 0.45f)},
      {"keyword",
       dark || hc ? keyword : mix(keyword, Color("IconView"), 0.58f)},
      {"control", token("CodeControl")},
      {"type", token("CodeType")},
      {"function", token("CodeFunction")},
      {"variable", token("CodeVariable")},
      {"constant", constant},
      {"number", token("CodeNumber")},
      {"string", token("CodeString")},
      {"comment", token("CodeComment")},
      {"added", token("DiffAdded")},
      {"removed", token("DiffRemoved")}};
  if (!growing || !Renderer.extendStream(text, ink, syntax)) {
    QFont body = font();
    const auto size = std::max(8.0, QFontInfo(body).pointSizeF() + zoom);
    body.setPointSizeF(size);
    Renderer.setCodeFont(
        Appearance ? Appearance->codeFont()
                   : QFontDatabase::systemFont(QFontDatabase::FixedFont));
    Renderer.render(text, true, prose, ink, Color("Link"),
                    Color("TabActiveText"), body, size * 0.94, syntax);
  }
  if (first != last) {
    const auto end = document()->characterCount() - 1;
    QTextCursor cursor(document());
    cursor.setPosition(std::min(first, end));
    cursor.setPosition(std::min(last, end), QTextCursor::KeepAnchor);
    setTextCursor(cursor);
  }
  fitHeight(document()->size().height());
  Layout.start(0);
}

void MessageText::resizeEvent(QResizeEvent *event) {
  QTextBrowser::resizeEvent(event);
  Layout.start(0);
}

void MessageText::refreshButton(QToolButton *button) {
  const auto label = copyCodeLabel();
  button->setToolTip(label);
  button->setAccessibleName(label);
  button->setIcon(chatIcon("copy", Color("SecondaryText")));
}

void MessageText::layoutPanels() {
  Panels = Renderer.codePanels();
  Quotes = Renderer.quoteBars();
  Inline = Renderer.inlineCodeRects();
  Headers = Renderer.tableHeaders();
  Rules = Renderer.tableRules();
  while (Copies.size() > Panels.size())
    delete Copies.takeLast().Button;
  while (Copies.size() < Panels.size()) {
    auto *copy = new QToolButton(viewport());
    copy->setObjectName("NeverDHarnessCopyCode");
    copy->setFocusPolicy(Qt::TabFocus);
    copy->setAutoRaise(true);
    copy->setCursor(Qt::PointingHandCursor);
    copy->setIconSize({16, 16});
    auto *feedback = new QTimer(copy);
    feedback->setSingleShot(true);
    connect(feedback, &QTimer::timeout, copy,
            [this, copy] { refreshButton(copy); });
    connect(copy, &QToolButton::clicked, this,
            [this, copy, feedback, index = Copies.size()] {
              const int position = Copies.at(index).Position;
              if (!Renderer.hasCodeAt(position))
                return;
              Renderer.copyCodeAt(position);
              copy->setIcon(chatIcon("check", Color("IconEdit")));
              copy->setToolTip(
                  QCoreApplication::translate("ChatTranscript", "Copied"));
              feedback->start(1400);
            });
    Copies.append({copy, feedback, -1});
  }
  for (qsizetype i = 0; i < Copies.size(); ++i) {
    auto &copy = Copies[i];
    const auto position = Panels.at(i).toMap().value("position").toInt();
    if (std::exchange(copy.Position, position) != position)
      copy.Feedback->stop();
    if (!copy.Feedback->isActive())
      refreshButton(copy.Button);
  }
  positionButtons();
  viewport()->update();
}

void MessageText::positionButtons() {
  for (qsizetype i = 0; i < Copies.size(); ++i) {
    const auto data = Panels.at(i).toMap();
    const auto frame = data["bounds"].toRectF().toAlignedRect();
    const int side = data["headerHeight"].toInt() - 4;
    auto *button = Copies.at(i).Button;
    const int right = std::min(frame.right() - horizontalScrollBar()->value(),
                               viewport()->width() - 1);
    button->setGeometry(right - side - 5, frame.top() + 5, side, side);
    button->show();
  }
}

void MessageText::paintEvent(QPaintEvent *event) {
  // Decorations are behind the selectable document and never become part
  // of its text, match ranges, copy operations or evidence links.
  QPainter p(viewport());
  p.translate(-horizontalScrollBar()->value(), -verticalScrollBar()->value());
  p.setRenderHint(QPainter::Antialiasing);
  const auto ink = Color("Text");
  const bool hc = Color.highContrast();
  const bool dark = Color.dark();
  const auto rule = hc ? Color("Border") : Color.layer(dark ? 0.095f : 0.122f);
  const auto code = Color(hc ? "Window" : "AlternateBase");
  const auto header = hc ? code : Color.layer(dark ? 0.065f : 0.053f);
  const auto secondary = Color.secondary();
  p.setPen(hc ? QPen(ink) : QPen(Qt::NoPen));
  p.setBrush(hc ? Color.paper() : Color.layer(dark ? 0.098f : 0.075f));
  for (const auto &box : std::as_const(Inline))
    p.drawRoundedRect(box.toRectF(), 4, 4);
  for (const auto &quote : std::as_const(Quotes)) {
    const auto box = quote.toRectF();
    p.fillRect(QRectF(isRightToLeft() ? box.right() - 3 : box.left(), box.top(),
                      3, box.height()),
               hc ? ink : secondary);
  }
  p.setBrush(header);
  for (const auto &box : std::as_const(Headers))
    p.drawRoundedRect(box.toRectF(), 5, 5);
  for (const auto &line : std::as_const(Rules))
    p.fillRect(line.toRectF(), rule);
  for (const auto &entry : std::as_const(Panels)) {
    const auto data = entry.toMap();
    const auto box = data["bounds"].toRectF().adjusted(0.5, 3, -0.5, -3);
    const auto height = data["headerHeight"].toReal();
    p.setPen(QPen(rule));
    p.setBrush(code);
    p.drawRoundedRect(box, 9, 9);
    p.setPen(Qt::NoPen);
    p.setBrush(header);
    auto band = box.adjusted(1, 1, -1, 0);
    band.setHeight(height - 1);
    p.drawRoundedRect(band, 8, 8);
    p.fillRect(QRectF(band.left(), band.bottom() - 8, band.width(), 8), header);
    p.setPen(secondary);
    const auto language = data["language"].toString().simplified();
    const auto label =
        band.adjusted(data["padding"].toReal(), 0, -height - 10, 0);
    p.drawText(
        label, Qt::AlignAbsolute | Qt::AlignLeft | Qt::AlignVCenter,
        fontMetrics().elidedText(language, Qt::ElideRight, int(label.width())));
  }
  p.end();
  QTextBrowser::paintEvent(event);
}

void MessageText::contextMenuEvent(QContextMenuEvent *event) {
  auto *menu = createStandardContextMenu(event->pos());
  menu->setAttribute(Qt::WA_DeleteOnClose);
  const int pos = cursorForPosition(event->pos()).position();
  if (Renderer.hasCodeAt(pos)) {
    menu->addSeparator();
    menu->addAction(chatIcon("copy", Color("IconEdit")), copyCodeLabel(), this,
                    [this, pos] { Renderer.copyCodeAt(pos); });
  }
  if (const auto selected = textCursor().selectedText(); !selected.isEmpty()) {
    menu->addAction(
        chatIcon("comment", Color("IconNavigation")),
        QCoreApplication::translate("neverd::gui::pluginui::ChatTranscript",
                                    "Quote in reply"),
        this, [this, selected] {
          QuoteSelection(
              QString(selected).replace(QChar::ParagraphSeparator, '\n'));
        });
  }
  if (ExtendMenu)
    ExtendMenu(*menu);
  menu->popup(event->globalPos());
}
} // namespace neverd::gui::pluginui
