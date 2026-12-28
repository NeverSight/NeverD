//===- ChatImages.cpp - Workbench chat image thumbnails ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ChatImages.h"

#include "Config.h"
#include "client/ImageInput.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QTimer>
#include <QToolButton>

namespace neverd::gui::pluginui {
namespace {
constexpr int TileSize = 58;

void preview(QWidget *parent, const QPixmap &pixmap, const ChatImage &image,
             std::function<void(const ChatImage &)> attach) {
  auto *dialog = new QDialog(parent);
  dialog->setObjectName("NeverDHarnessImagePreview");
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setWindowTitle(image.Title);
  auto *layout = new QVBoxLayout(dialog);
  auto *area = new QScrollArea(dialog);
  area->setAlignment(Qt::AlignCenter);
  area->setFrameShape(QFrame::NoFrame);
  auto *label = new QLabel(area);
  area->setWidget(label);
  layout->addWidget(area);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
  auto *actual = buttons->addButton("100%", QDialogButtonBox::ActionRole);
  actual->setCheckable(true);
  const auto resizePreview = [=](bool original) {
    const auto size = area->viewport()->size();
    label->setPixmap(original || (pixmap.width() <= size.width() &&
                                  pixmap.height() <= size.height())
                         ? pixmap
                         : pixmap.scaled(size, Qt::KeepAspectRatio,
                                         Qt::SmoothTransformation));
    label->adjustSize();
    actual->setText(original ? QCoreApplication::translate("ImageStrip", "Fit")
                             : "100%");
  };
  QObject::connect(actual, &QPushButton::toggled, label, resizePreview);
  if (attach) {
    auto *again = buttons->addButton(
        QCoreApplication::translate("ImageStrip", "Attach again"),
        QDialogButtonBox::ActionRole);
    QObject::connect(again, &QPushButton::clicked, dialog, [=] {
      dialog->accept();
      attach(image);
    });
  }
  QObject::connect(buttons, &QDialogButtonBox::rejected, dialog,
                   &QDialog::reject);
  layout->addWidget(buttons);
  const auto limit = parent->screen()->availableSize() * 0.85;
  dialog->resize(
      (pixmap.size() + QSize(36, 84)).expandedTo({410, 240}).boundedTo(limit));
  dialog->open();
  resizePreview(false);
}

class Tile final : public QToolButton {
public:
  Tile(ChatImages *strip, const ChatImage &image)
      : QToolButton(strip), Strip(strip), Image(image) {
    setObjectName("NeverDHarnessImage");
    setAutoRaise(true);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(TileSize, TileSize);
    setIconSize({TileSize - 6, TileSize - 6});
    setAccessibleName(QCoreApplication::translate("ImageStrip", "View image"));
    setToolTip(Qt::convertFromPlainText(image.Title));
    connect(this, &QToolButton::clicked, this, [this] { load(true); });
  }

private:
  void paintEvent(QPaintEvent *event) override {
    if (!Requested) {
      Requested = true;
      QTimer::singleShot(0, this, [this] { load(false); });
    }
    QToolButton::paintEvent(event);
  }

  void load(bool full) {
    auto receive = [tile = QPointer<Tile>(this), full](const QByteArray &png) {
      if (!tile)
        return;
      QPixmap pixmap;
      if (png.isEmpty() || !pixmap.loadFromData(png, "PNG")) {
        tile->setText("!");
        tile->setToolTip(
            QCoreApplication::translate("ImageStrip", "Unavailable"));
        return;
      }
      if (full) {
        preview(tile, pixmap, {tile->Image.Title, png, {}},
                tile->Strip->Attach);
      } else {
        // Crop only the thumbnail. The viewer always opens the whole image.
        const auto size = tile->iconSize();
        const auto scale = tile->devicePixelRatioF();
        QPixmap thumb(size * scale);
        thumb.setDevicePixelRatio(scale);
        thumb.fill(Qt::transparent);
        QPainter painter(&thumb);
        painter.setRenderHints(QPainter::Antialiasing |
                               QPainter::SmoothPixmapTransform);
        QPainterPath mask;
        mask.addRoundedRect(QRectF(QPointF(), size), 7, 7);
        painter.setClipPath(mask);
        const auto side = qMin(pixmap.width(), pixmap.height());
        painter.drawPixmap(QRect(QPoint(), size), pixmap,
                           QRect((pixmap.width() - side) / 2,
                                 (pixmap.height() - side) / 2, side, side));
        painter.end();
        tile->setIcon(QIcon(thumb));
      }
    };
    if (Image.Key.isEmpty())
      receive(Image.Png);
    else if (Strip->Read)
      Strip->Read(Image.Key, receive);
  }

  bool Requested = false;
  ChatImages *Strip;
  ChatImage Image;
};
} // namespace

ChatImages::ChatImages(QWidget *parent) : QScrollArea(parent) {
  setFrameShape(QFrame::NoFrame);
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  const auto fit = [this](int, int maximum) {
    setFixedHeight(TileSize +
                   (maximum ? horizontalScrollBar()->sizeHint().height() : 0));
  };
  connect(horizontalScrollBar(), &QScrollBar::rangeChanged, this, fit);
  fit(0, 0);
  viewport()->setAutoFillBackground(false);
  hide();
}

bool ChatImages::accepts(const QMimeData *mime) {
  return mime && (mime->hasImage() ||
                  (mime->hasUrls() && harness::imageFiles(mime->urls())));
}

bool ChatImages::insert(const QMimeData *mime, QString &error) {
  if (mime->hasImage()) {
    const auto png =
        harness::imagePng(qvariant_cast<QImage>(mime->imageData()), error);
    return !png.isEmpty() &&
           add({QCoreApplication::translate("neverd::harness::ComposerImages",
                                            "Screenshot"),
                png,
                {}},
               error);
  }
  for (const auto &url : mime->urls()) {
    const auto png = harness::imageFilePng(url, error);
    if (png.isEmpty() ||
        !add({QFileInfo(url.toLocalFile()).fileName(), png, {}}, error))
      return false;
  }
  return true;
}

bool ChatImages::add(const ChatImage &image, QString &error) {
  for (const auto &existing : Pictures)
    if (existing.Png == image.Png)
      return true;
  if (Pictures.size() >= harness::kImagesPerInput) {
    error = QCoreApplication::translate("ImageAttachments",
                                        "Attach up to %1 images per message.")
                .arg(harness::kImagesPerInput);
    return false;
  }
  auto next = Pictures;
  next.append(image);
  setPictures(std::move(next));
  horizontalScrollBar()->setValue(horizontalScrollBar()->maximum());
  return true;
}

void ChatImages::setPictures(ChatPictures pictures) {
  Pictures = std::move(pictures);
  if (auto *old = takeWidget()) {
    old->setParent(this);
    old->hide();
    old->deleteLater();
  }
  if (!empty()) {
    auto *row = new QWidget;
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    for (qsizetype i = 0; i < Pictures.size(); ++i) {
      auto *tile = new Tile(this, Pictures.at(i));
      layout->addWidget(tile);
      if (Changed) {
        auto *remove = new QToolButton(tile);
        remove->setObjectName("NeverDHarnessRemoveImage");
        remove->setText(QStringLiteral("×"));
        remove->setAccessibleName(
            QCoreApplication::translate("ImageStrip", "Remove image"));
        remove->setToolTip(remove->accessibleName());
        remove->setCursor(Qt::PointingHandCursor);
        remove->setFixedSize(18, 18);
        remove->setStyleSheet(
            "QToolButton { border: 1px solid palette(mid); border-radius: 9px; "
            "background: palette(window); color: palette(window-text); }"
            "QToolButton:hover, QToolButton:focus { background: "
            "palette(highlight); "
            "color: palette(highlighted-text); }");
        remove->move(TileSize - remove->width(), 0);
        connect(remove, &QToolButton::clicked, this, [this, i] {
          auto next = Pictures;
          next.removeAt(i);
          setPictures(std::move(next));
        });
      }
    }
    row->setFixedSize(layout->sizeHint());
    setWidget(row);
    row->setAutoFillBackground(false);
  }
  setVisible(!empty());
  if (Changed)
    Changed();
}
} // namespace neverd::gui::pluginui
