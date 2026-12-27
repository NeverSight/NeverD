//===- LineageGraph.cpp - Paged comparison graph rendering ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Draws original report endpoints and distinct parallel evidence. Native
/// matching and function lineage remain wholly in the engine.
//===----------------------------------------------------------------------===//

#include "LineageGraph.h"

#include "../ResourceLimits.h"
#include "SingleLineText.h"
#include "Theme.h"

#include <QFontMetricsF>
#include <QGraphicsPathItem>
#include <QGraphicsRectItem>
#include <QGraphicsTextItem>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPainterPath>
#include <QResizeEvent>
#include <QTextCursor>
#include <QTextDocument>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace neverd::gui {
LineageGraph::LineageGraph(QWidget *Parent) : QGraphicsView(Parent) {
  setScene(new QGraphicsScene(this));
  setRenderHint(QPainter::Antialiasing);
  setDragMode(ScrollHandDrag);
  setTransformationAnchor(AnchorUnderMouse);
  setAccessibleName(
      tr("Version comparison diagram for the current report page"));
  connect(&Theme::instance(), &Theme::changed, this, &LineageGraph::rebuild);
}
void LineageGraph::setReports(QJsonArray Rows) {
  Reports = std::move(Rows);
  rebuild();
  fit();
}
void LineageGraph::setLabels(const QMap<QString, QString> &Names) {
  Labels = Names;
  rebuild();
}
void LineageGraph::setCurrentReport(const QString &ID) {
  const auto &Theme = Theme::instance();
  if (auto *Old = Paths.value(CurrentReport)) {
    Old->setPen(QPen(Theme.color(ColorRole::GraphEdgeNormal)));
    Old->setZValue(-2);
  }
  CurrentReport = ID;
  if (auto *Line = Paths.value(ID)) {
    Line->setPen(QPen(Theme.color(ColorRole::GraphEdgeSelected), 2));
    Line->setZValue(-1);
  }
}
void LineageGraph::setCurrentVersion(const QString &ID) {
  const auto &Theme = Theme::instance();
  if (auto *Old = Nodes.value(CurrentVersion)) {
    Old->setPen(QPen(Theme.color(ColorRole::GraphNodeBorder)));
    Old->setBrush(Theme.color(ColorRole::GraphNodeBody));
  }
  CurrentVersion = ID;
  if (auto *Node = Nodes.value(ID)) {
    Node->setPen(QPen(Theme.color(ColorRole::GraphNodeBorderSelected), 2));
    Node->setBrush(Theme.color(ColorRole::GraphNodeTitle));
  }
}
void LineageGraph::fit() {
  AutoFit = true;
  if (scene()->items().isEmpty())
    return;
  fitInView(scene()->sceneRect(), Qt::KeepAspectRatio);
  if (transform().m11() > 1)
    resetTransform();
}
void LineageGraph::zoom(bool In) {
  const auto Step = ::neverd::limits::gui::kComparisonZoomStep;
  const auto Current = transform().m11();
  const auto Target = std::clamp(Current * (In ? Step : 1 / Step),
                                 ::neverd::limits::gui::kComparisonMinimumZoom,
                                 ::neverd::limits::gui::kComparisonMaximumZoom);
  // Fitting a large page can go below the manual zoom range. Zooming in must
  // reenter that range; zooming out must never enlarge the fitted diagram.
  if ((In && Target <= Current) || (!In && Target >= Current))
    return;
  AutoFit = false;
  scale(Target / Current, Target / Current);
}
void LineageGraph::rebuild() {
  Paths.clear();
  Nodes.clear();
  scene()->clear();
  QMap<QString, QPointF> Positions;
  QMap<QString, QString> Names = Labels;
  for (const auto &Value : Reports) {
    const auto R = Value.toObject();
    Positions[R["primary_version"].toString()] = {};
    Positions[R["secondary_version"].toString()] = {};
    for (const auto &Side :
         {QStringLiteral("primary"), QStringLiteral("secondary")})
      if (!R[Side + "_label"].toString().isEmpty())
        Names[R[Side + "_version"].toString()] = R[Side + "_label"].toString();
  }
  Positions.remove(QString());
  auto TitleFont = font();
  TitleFont.setWeight(QFont::Medium);
  const QFontMetricsF Metrics(TitleFont);
  const auto Height = Metrics.height() * 3;
  const auto Width = Metrics.horizontalAdvance(QString(24, 'M'));
  // Lay out unit boxes first. A chord of sqrt(2) separates neighbors by
  // at least one full box on one axis. A pair needs only horizontal room.
  const auto Count = Positions.size();
  const auto Radius =
      Count <= 1 ? 0.0
      : Count == 2
          ? 0.5
          : std::numbers::sqrt2 / (2 * std::sin(std::numbers::pi / Count));
  int N = 0;
  for (auto It = Positions.begin(); It != Positions.end(); ++It, ++N) {
    const auto Angle = 2 * std::numbers::pi * N / Count;
    It.value() =
        QPointF((Width + Height) * Radius * std::cos(Angle),
                (Height + Metrics.height() * 1.5) * Radius * std::sin(Angle));
  }
  const auto &Theme = Theme::instance();
  setBackgroundBrush(Theme.color(ColorRole::GraphBackground));
  QMap<QString, int> Parallel;
  for (const auto &Value : Reports) {
    const auto R = Value.toObject();
    const auto A = R["primary_version"].toString(),
               B = R["secondary_version"].toString();
    if (!Positions.contains(A) || !Positions.contains(B))
      continue;
    const auto Key = std::min(A, B) + ':' + std::max(A, B);
    const int Order = Parallel[Key]++;
    const auto Start = Positions[A], End = Positions[B];
    QPainterPath Path(Start);
    if (A == B)
      Path.cubicTo(Start + QPointF(Width, -Height * (Order + 2)),
                   Start + QPointF(-Width, -Height * (Order + 2)), Start);
    else {
      const auto Delta = End - Start;
      const auto Length = std::hypot(Delta.x(), Delta.y());
      const auto Bend = ((Order + 1) / 2) * Height * (Order % 2 ? 1 : -1);
      Path.quadTo((Start + End) / 2 +
                      QPointF(-Delta.y(), Delta.x()) * (Bend / Length),
                  End);
    }
    auto *Line =
        scene()->addPath(Path, QPen(Theme.color(ColorRole::GraphEdgeNormal)));
    Line->setZValue(-2);
    Paths.insert(R["id"].toString(), Line);
    Line->setToolTip(tr("Source report: %1\nComparison direction: %2 → %3")
                         .arg(R["id"].toString(), A, B));
    Line->setData(0, "report");
    Line->setData(1, R["id"].toString());
  }
  for (auto It = Positions.begin(); It != Positions.end(); ++It) {
    auto *Node =
        scene()->addRect(QRectF(-Width / 2, -Height / 2, Width, Height),
                         QPen(Theme.color(ColorRole::GraphNodeBorder)),
                         QBrush(Theme.color(ColorRole::GraphNodeBody)));
    Nodes.insert(It.key(), Node);
    Node->setPos(It.value());
    Node->setData(0, "version");
    Node->setData(1, It.key());
    Node->setToolTip(Names.value(It.key(), It.key()) + '\n' + It.key());
    auto *Text = new QGraphicsTextItem(Node);
    Text->setFont(font());
    Text->document()->setDocumentMargin(0);
    Text->setDefaultTextColor(Theme.chrome("Text"));
    const auto Inset = Metrics.height() * 0.65;
    const auto TitleWidth = Width - 2 * Inset;
    const auto Name = singleLineDisplayText(Names.value(It.key(), It.key()));
    const auto Label = Metrics.elidedText(
        middleElisionSource(Name, Metrics, TitleWidth,
                            ::neverd::limits::gui::kLineageTextEdgeUnits),
        Qt::ElideMiddle, TitleWidth);
    QTextCursor Cursor(Text->document());
    QTextCharFormat Title;
    Title.setFont(TitleFont);
    Cursor.insertText(Label, Title);
    QTextCharFormat Digest;
    Digest.setForeground(Theme.chrome("SecondaryText"));
    Cursor.insertBlock();
    Cursor.insertText(
        It.key().left(::neverd::limits::gui::kLineageDigestDisplayCharacters),
        Digest);
    Text->setPos(-Width / 2 + Inset, -Text->boundingRect().height() / 2);
  }
  setCurrentReport(CurrentReport);
  setCurrentVersion(CurrentVersion);
  const auto Margin = Metrics.height();
  scene()->setSceneRect(
      scene()->itemsBoundingRect().adjusted(-Margin, -Margin, Margin, Margin));
}
void LineageGraph::mouseDoubleClickEvent(QMouseEvent *Event) {
  auto *Item = itemAt(Event->pos());
  while (Item && Item->data(0).isNull())
    Item = Item->parentItem();
  if (Item) {
    if (Item->data(0) == "version")
      emit versionActivated(Item->data(1).toString());
    else if (Item->data(0) == "report")
      emit reportActivated(Item->data(1).toString());
    Event->accept();
    return;
  }
  QGraphicsView::mouseDoubleClickEvent(Event);
}
void LineageGraph::changeEvent(QEvent *Event) {
  QGraphicsView::changeEvent(Event);
  if (Event->type() == QEvent::FontChange) {
    rebuild();
    if (AutoFit)
      fit();
  }
}
void LineageGraph::resizeEvent(QResizeEvent *Event) {
  QGraphicsView::resizeEvent(Event);
  if (AutoFit)
    fit();
}
void LineageGraph::wheelEvent(QWheelEvent *Event) {
  if (Event->modifiers().testFlag(Qt::ControlModifier)) {
    zoom(Event->angleDelta().y() > 0);
    Event->accept();
    return;
  }
  QGraphicsView::wheelEvent(Event);
}
} // namespace neverd::gui
