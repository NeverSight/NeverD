#include "NavigationBand.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "AddressSpace.h"
#include "DevicePixels.h"
#include "Session.h"
#include "Theme.h"
#include "WorkerCodes.h"

#include <QCoreApplication>
#include <QHelpEvent>
#include <QJsonArray>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QTextDocument>
#include <QToolTip>
#include <algorithm>
#include <array>
#include <numeric>

namespace neverd::gui {
namespace {

struct LegendEntry {
  AddressClass addressClass;
  const char *text;
};
constexpr LegendEntry Legend[] = {
    {AddressClass::LibraryFunction,
     QT_TRANSLATE_NOOP("NavigationBand", "Library function")},
    {AddressClass::RegularFunction,
     QT_TRANSLATE_NOOP("NavigationBand", "Regular function")},
    {AddressClass::Instruction,
     QT_TRANSLATE_NOOP("NavigationBand", "Instruction")},
    {AddressClass::Data, QT_TRANSLATE_NOOP("NavigationBand", "Data")},
    {AddressClass::Unexplored,
     QT_TRANSLATE_NOOP("NavigationBand", "Unexplored")},
    {AddressClass::External,
     QT_TRANSLATE_NOOP("NavigationBand", "External symbol")},
};

struct LegendCell {
  QString text;
  QRect slot;
};

// Use the same geometry for the toolbar hint, paint and tooltip. Fit whole
// rows of six, three, two or one; avoid leaving a lone key on a second line.
constexpr int LegendCount = std::size(Legend);
constexpr int CaptionInset =
    ::neverd::limits::gui_config::kNavigationBandSwatchSize +
    ::neverd::limits::gui_config::kNavigationBandSwatchGap;
auto legendCells(const QFontMetrics &metrics, const QRect &track) {
  namespace config = ::neverd::limits::gui_config;
  const int line =
      std::max(config::kNavigationBandLegendHeight, metrics.height() + 2);
  const int gap = config::kNavigationBandLegendEntryGap;
  std::array<LegendCell, LegendCount> cells;
  for (int i = 0; i < LegendCount; ++i) {
    auto &cell = cells[i];
    cell.text = QCoreApplication::translate("NavigationBand", Legend[i].text);
    cell.slot.setSize(
        QSize(std::min(track.width(),
                       CaptionInset + metrics.horizontalAdvance(cell.text) + 2),
              line));
  }

  std::array<int, LegendCount> widths;
  int columns = LegendCount;
  for (;; --columns) {
    if (LegendCount % columns)
      continue;
    widths.fill(0);
    for (int i = 0; i < LegendCount; ++i)
      widths[i % columns] =
          std::max(widths[i % columns], cells[i].slot.width());
    if (columns == 1 || std::accumulate(widths.begin(), widths.end(), 0) +
                                (columns - 1) * gap <=
                            track.width())
      break;
  }
  int x = track.left();
  for (int i = 0; i < LegendCount; ++i) {
    if (i % columns == 0)
      x = track.left();
    cells[i].slot.moveTo(x, track.bottom() + 1 + (i / columns) * line);
    x += widths[i % columns] + gap;
  }
  return cells;
}

// Keep the pointer centered on its address, even at the ends of the map.
// The head fits the side margins. Outline the stem too: yellow alone can
// disappear against the warmer address classes.
void paintPosition(QPainter &painter, const QRect &band, int x) {
  constexpr int half = ::neverd::limits::gui_config::kNavigationBandMargin;
  const auto &theme = Theme::instance();
  DevicePixels device(painter);
  const auto head =
      device.outline({x - half, band.top() - half, 2 * half, half}, 1);
  const auto stem = device.outline({x - 2, band.top(), 4, band.height()}, 1);
  const QPointF pin[] = {head.topLeft(),     head.topRight(),   stem.topRight(),
                         stem.bottomRight(), stem.bottomLeft(), stem.topLeft()};
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(
      QPen(theme.color(ColorRole::NavCursorOutline), device.width(1)));
  painter.setBrush(theme.color(ColorRole::NavCursor));
  painter.drawPolygon(pin, std::size(pin));
}
} // namespace

NavigationBand::NavigationBand(Session &session, AddressSpace &space,
                               QWidget *parent)
    : QWidget(parent), session_(session), space_(space) {
  setMouseTracking(true);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  refresh_.setSingleShot(true);
  refresh_.setInterval(::neverd::limits::gui::kNavigationBandRefreshDebounceMs);
  connect(&refresh_, &QTimer::timeout, this, &NavigationBand::requestOverview);
  connect(&session_, &Session::opened, this, [this] {
    // The initial listing needs this address map before it can navigate.
    refresh_.stop();
    requestOverview();
  });
  connect(&session_, &Session::generationChanged, this,
          [this] { refresh_.start(); });
  connect(&session_, &Session::revisionChanged, this, [this] {
    if (!session_.queries().sourceDisplayOnly())
      refresh_.start();
  });
  connect(&session_, &Session::unloaded, this, [this] {
    classes_.clear();
    space_.clear();
    current_.reset();
    setHover(std::nullopt);
    emit spaceChanged();
    update();
  });
  connect(&Theme::instance(), &Theme::changed, this,
          qOverload<>(&QWidget::update));
}

QSize NavigationBand::sizeHint() const {
  return {800, minimumSizeHint().height()};
}
QSize NavigationBand::minimumSizeHint() const {
  return {120,
          legendCells(fontMetrics(), trackRect()).back().slot.bottom() + 1};
}

QRect NavigationBand::trackRect() const {
  namespace config = ::neverd::limits::gui_config;
  const int margin = config::kNavigationBandMargin;
  return {margin, 0, std::max(1, width() - 2 * margin),
          config::kNavigationBandRowHeight};
}

void NavigationBand::requestOverview() {
  if (!session_.loaded())
    return;
  const quint64 serial = ++serial_;
  session_.read(
      QStringLiteral("overview"), {{"buckets", trackRect().width()}}, this,
      [this, serial](const QJsonObject &payload) {
        if (serial != serial_)
          return;
        classes_ = payload.value("buckets").toString().toLatin1();
        space_.reset(payload.value("regions").toArray());
        emit spaceChanged();
        update();
      },
      {}, QueryService::QuerySpec::Visible);
}

void NavigationBand::setCurrent(std::optional<Address> address) {
  if (address == current_)
    return;
  current_ = address;
  update();
}

std::optional<Address> NavigationBand::addressAtX(int x) const {
  const QRect band = trackRect();
  if (space_.empty() || band.width() <= 0)
    return std::nullopt;
  const long double fraction = std::clamp<long double>(
      (x - band.left()) / (long double)band.width(), 0, 1);
  return space_.addressAt(static_cast<Address>(
      fraction * std::max<Address>(1, space_.total() - 1)));
}

void NavigationBand::resizeEvent(QResizeEvent *event) {
  QWidget::resizeEvent(event);
  if (event->size().width() != event->oldSize().width()) {
    setHover(std::nullopt);
    updateGeometry();
    refresh_.start();
  }
}

void NavigationBand::paintEvent(QPaintEvent *) {
  namespace config = ::neverd::limits::gui_config;
  // The band lies on its toolbar's background.
  QPainter painter(this);
  const auto &theme = Theme::instance();
  const QRect track = trackRect();
  const int height = config::kNavigationBandBandHeight;
  const QRect band(track.left(), (track.height() - height) / 2, track.width(),
                   height);
  painter.fillRect(band, theme.navigationColor(0));
  auto highlight = hoverLegend_;
  if (!classes_.isEmpty()) {
    const qreal step = band.width() / qreal(classes_.size());
    // Merge runs of one class into single rectangles.
    int start = 0;
    for (int i = 1; i <= classes_.size(); ++i) {
      if (i < classes_.size() && classes_[i] == classes_[start])
        continue;
      const int cls = classes_[start] - '0';
      const QRectF run(band.left() + start * step, band.top(),
                       (i - start) * step, band.height());
      const auto color = theme.navigationColor(cls);
      painter.fillRect(run, color);
      // Trace the matching runs in the existing gutter. Keep even narrow
      // ranges in place and leave the other colors at their full contrast.
      if (highlight == static_cast<AddressClass>(cls)) {
        constexpr int mark = (config::kNavigationBandRowHeight - height) / 6;
        painter.fillRect(
            QRectF(run.left(), run.bottom() + mark, run.width(), mark), color);
      }
      start = i;
    }
  }
  // Bracket the preview without covering a single bucket. The lower tick
  // stays visible when the real cursor and the preview coincide.
  const auto hover = hoverX_ ? addressAtX(*hoverX_) : std::nullopt;
  const auto strong = theme.chrome("Text");
  if (hover) {
    for (int y : {band.top() - 4, band.bottom() + 1})
      fillDeviceLine(painter, QRect(*hoverX_ - 1, y, 2, 4), Qt::Vertical,
                     strong);
    if (!classes_.isEmpty()) {
      const auto bucket =
          (*hoverX_ - band.left()) * classes_.size() / band.width();
      highlight = static_cast<AddressClass>(classes_[bucket] - '0');
    }
  }
  if (current_ && !space_.empty()) {
    const long double fraction =
        static_cast<long double>(space_.linearOf(*current_)) /
        std::max<Address>(1, space_.total());
    paintPosition(painter, band,
                  qRound(band.left() + double(fraction) * band.width()));
  }
  // Mirror only the legend. Address order on the track does not change.
  painter.setRenderHint(QPainter::Antialiasing);
  const auto metrics = fontMetrics();
  const auto cells = legendCells(metrics, track);
  const int side = config::kNavigationBandSwatchSize;
  const auto ink = theme.chrome(QStringLiteral("SecondaryText"));
  for (int i = 0; i < LegendCount; ++i) {
    const auto &cell = cells[i];
    const QRect swatch = QStyle::visualRect(
        layoutDirection(), rect(),
        QRect(cell.slot.left(),
              cell.slot.top() + (cell.slot.height() - side) / 2, side, side));
    const auto label = cell.slot.adjusted(CaptionInset, 0, 0, 0);
    const bool active = highlight == Legend[i].addressClass;
    {
      DevicePixels device(painter);
      const auto radius = device.length(config::kNavigationBandSwatchRadius);
      painter.setPen(Qt::NoPen);
      painter.setBrush(
          theme.navigationColor(static_cast<int>(Legend[i].addressClass)));
      painter.drawRoundedRect(device.rect(swatch), radius, radius);
      if (active) {
        painter.setPen(QPen(strong, device.width(1)));
        painter.setBrush(Qt::NoBrush);
        const auto ring = device.outline(swatch.adjusted(-2, -2, 2, 2), 1);
        painter.drawRoundedRect(ring, radius + device.length(2),
                                radius + device.length(2));
      }
    }
    painter.setPen(active ? strong : ink);
    painter.drawText(
        QStyle::visualRect(layoutDirection(), rect(), label),
        QStyle::visualAlignment(layoutDirection(), Qt::AlignLeft) |
            Qt::AlignVCenter,
        metrics.elidedText(cell.text, Qt::ElideRight, label.width()));
  }
  // Borrow only the space left by a complete legend. Prefer the full address
  // to a truncated region name. Use the code face, not the listing's zoom.
  const auto &last = cells.back().slot;
  if (!hover || cells.front().slot.top() != last.top())
    return;
  const int room =
      track.right() - last.right() - config::kNavigationBandLegendEntryGap;
  auto face = font();
  face.setFamily(theme.codeFont().family());
  painter.setFont(face);
  const auto [prefix, digits] = location(*hover);
  const auto code = painter.fontMetrics();
  const int flags = Qt::AlignAbsolute | Qt::AlignLeft | Qt::AlignVCenter |
                    Qt::TextForceLeftToRight | Qt::TextSingleLine;
  const int digitWidth = code.size(flags, digits).width();
  if (digitWidth > room)
    return;
  int prefixWidth = code.size(flags, prefix).width();
  if (prefixWidth > room - digitWidth)
    prefixWidth = 0;
  // Mirror the readout as one unit; its segment:address order stays fixed.
  const int total = prefixWidth + digitWidth;
  const QRect readout = QStyle::visualRect(
      layoutDirection(), rect(),
      QRect(track.right() + 1 - total, last.top(), total, last.height()));
  if (prefixWidth) {
    painter.setPen(ink);
    painter.drawText(readout.adjusted(0, 0, -digitWidth, 0), flags, prefix);
  }
  painter.setPen(strong);
  painter.drawText(readout.adjusted(prefixWidth, 0, 0, 0), flags, digits);
}

NavigationBand::Location NavigationBand::location(Address address) const {
  const auto *region = space_.regionOf(address);
  const auto prefix = region && !region->name.isEmpty()
                          ? region->name + QLatin1Char(':')
                          : QString();
  return {prefix, displayAddress(address, session_.bitness() == 64 ? 16 : 8)};
}

void NavigationBand::setHover(std::optional<int> x,
                              std::optional<AddressClass> legend) {
  if (hoverX_ != x || hoverLegend_ != legend) {
    hoverX_ = x;
    hoverLegend_ = legend;
    update();
  }
}

void NavigationBand::mousePressEvent(QMouseEvent *event) {
  if (event->button() == Qt::LeftButton && trackRect().contains(event->pos()))
    if (const auto address = addressAtX(event->pos().x())) {
      setHover(event->pos().x());
      emit navigateRequested(*address);
      return;
    }
  setHover(std::nullopt);
}

void NavigationBand::mouseMoveEvent(QMouseEvent *event) {
  const auto track = trackRect();
  const bool over = !space_.empty() && track.contains(event->pos());
  std::optional<AddressClass> legend;
  if (!event->buttons() && !classes_.isEmpty() &&
      event->pos().y() > track.bottom()) {
    const auto pos = QStyle::visualPos(layoutDirection(), rect(), event->pos());
    const auto cells = legendCells(fontMetrics(), track);
    for (int i = 0; i < LegendCount; ++i)
      if (cells[i].slot.contains(pos)) {
        legend = Legend[i].addressClass;
        break;
      }
  }
  setHover(over && (!event->buttons() || event->buttons() == Qt::LeftButton)
               ? std::optional(event->pos().x())
               : std::nullopt,
           legend);
  if (over && (event->buttons() & Qt::LeftButton))
    if (const auto address = addressAtX(event->pos().x()))
      emit navigateRequested(*address);
}

bool NavigationBand::event(QEvent *event) {
  if (event->type() == QEvent::Leave || event->type() == QEvent::Hide ||
      event->type() == QEvent::LayoutDirectionChange ||
      event->type() == QEvent::FontChange ||
      event->type() == QEvent::LanguageChange)
    setHover(std::nullopt);
  // A translation can wrap the legend even when the toolbar did not resize.
  if (event->type() == QEvent::LanguageChange ||
      event->type() == QEvent::FontChange) {
    updateGeometry();
    update();
  }
  if (event->type() == QEvent::ToolTip) {
    auto *help = static_cast<QHelpEvent *>(event);
    if (trackRect().contains(help->pos()))
      if (const auto address = addressAtX(help->pos().x())) {
        const auto [prefix, digits] = location(*address);
        QToolTip::showText(help->globalPos(),
                           Qt::convertFromPlainText(prefix + digits), this);
        return true;
      }
    if (help->pos().y() > trackRect().bottom()) {
      for (const auto &cell : legendCells(fontMetrics(), trackRect())) {
        const auto slot =
            QStyle::visualRect(layoutDirection(), rect(), cell.slot);
        if (slot.contains(help->pos()) &&
            fontMetrics().horizontalAdvance(cell.text) >
                slot.width() - CaptionInset) {
          QToolTip::showText(help->globalPos(), cell.text, this, slot);
          return true;
        }
      }
    }
    QToolTip::hideText();
    return true;
  }
  return QWidget::event(event);
}

} // namespace neverd::gui
