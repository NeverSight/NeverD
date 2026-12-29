//===- TerminalImages.cpp - Review chat images ----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use the desktop decoder and the active Harness conversation. Preview the
/// exact PNG that will be attached, without a window server or terminal image
/// protocol. Attaching never submits the draft.

#include "Config.h"
#include "TerminalPalette.h"
#include "TerminalScreen.h"
#include "client/ImageInput.h"

#include <QFileInfo>
#include <QFutureWatcher>
#include <QPainter>
#include <QPromise>
#include <QtConcurrentRun>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

namespace neverd::harness::terminal {
namespace {
using namespace ftxui;

QString unavailable() {
  return guiText("ImageAttachments", "An attached image is missing or changed. "
                                     "Remove it and attach it again.");
}

QString tooMany() {
  return guiText("neverd::harness::HarnessController",
                 "Attach up to %1 images per message.")
      .arg(kImagesPerInput);
}

struct PictureFile {
  QString Name;
  QByteArray Png;
};

struct Batch {
  QList<PictureFile> Files;
  QString Error;
};

struct Decoded {
  QByteArray Png;
  QImage Image;
};

// Render two vertical samples per terminal cell. The monochrome fallback
// conveys light and dark regions even when colors are entirely disabled.
class Raster final : public Node {
public:
  explicit Raster(QImage pixels) : Pixels(std::move(pixels)) {}
  void ComputeRequirement() override {
    requirement_.min_x = Pixels.width();
    requirement_.min_y = Pixels.height() / 2;
  }
  void Render(Screen &screen) override {
    const bool mono = Terminal::ColorSupport() == Terminal::Color::Palette1;
    const auto rgb = [](QRgb c) {
      return Color::RGB(qRed(c), qGreen(c), qBlue(c));
    };
    for (int y = 0; y < Pixels.height() / 2 && box_.y_min + y <= box_.y_max;
         ++y) {
      const auto *upper =
          reinterpret_cast<const QRgb *>(Pixels.constScanLine(2 * y));
      const auto *lower =
          reinterpret_cast<const QRgb *>(Pixels.constScanLine(2 * y + 1));
      for (int x = 0; x < Pixels.width() && box_.x_min + x <= box_.x_max; ++x) {
        auto &cell = screen.CellAt(box_.x_min + x, box_.y_min + y);
        if (mono) {
          static constexpr char Ramp[] = " .:-=+*#%@";
          cell.character = Ramp[(qGray(upper[x]) + qGray(lower[x])) * 9 / 510];
        } else {
          cell.character = "▀";
          cell.foreground_color = rgb(upper[x]);
          cell.background_color = rgb(lower[x]);
        }
      }
    }
  }

private:
  QImage Pixels;
};

} // namespace

struct ImagePreview {
  enum class Origin { Local, Draft, History, Queue };
  Origin From = Origin::Local;
  QString Project, Session;
  bool Side = false;
  QVariantMap Reference;
  QList<PictureFile> Files;
  int Index = 0;
  QString Progress;
  bool Reading = false;
  QImage Original, Pixels;
  QPoint Offset;
  ftxui::Box Bounds;
  std::optional<QPoint> Drag;
  int Zoom = 1;

  // Paint only the visible rectangle. Zooming a large photo does not allocate
  // a full-size enlarged copy. Streaming updates reuse the last raster.
  void layout(QSize area) {
    if (Pixels.size() == area)
      return;
    auto scaled = Original.size().scaled(area, Qt::KeepAspectRatio);
    scaled = QSize(qMax(1, scaled.width()), qMax(1, scaled.height())) * Zoom;
    auto limit = [](int delta, int excess) {
      // Centering rounds down. On an odd-width terminal the remaining
      // sample belongs to the right edge and must still be reachable.
      const int span = qMax(0, excess);
      return std::clamp(delta, -span / 2, span - span / 2);
    };
    const auto overflow = scaled - area;
    Offset = {limit(Offset.x(), overflow.width()),
              limit(Offset.y(), overflow.height())};
    Pixels = QImage(area, QImage::Format_RGB32);
    Pixels.fill(qRgb(24, 24, 24));
    QPainter painter(&Pixels);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(
        QRect(QPoint(-overflow.width() / 2, -overflow.height() / 2) - Offset,
              scaled),
        Original);
  }
};

int imageCount(const QVariantList &context) {
  return static_cast<int>(
      std::count_if(context.cbegin(), context.cend(), [](const QVariant &item) {
        return field(item.toMap(), "kind") == "image";
      }));
}

QString imageSummary(int count) {
  return count ? guiText("InputQueue", "Images (%1)").arg(count) : QString{};
}

QString inputSummary(const QVariantMap &row) {
  const auto label = imageSummary(imageCount(row.value("context").toList()));
  const auto text = field(row, "text");
  return label.isEmpty() ? text
                         : (text.isEmpty() ? label : label + "  " + text);
}

void WorkspaceScreen::addImages(const QString &initial, Action back,
                                bool preview) {
  const auto key = chatKey();
  auto start = [this, key, back](const QString &input, bool paste = false) {
    if (key != chatKey()) {
      chat();
      Feedback = guiText(
          "neverd::harness::HarnessController",
          "The destination conversation changed. Attach the image again.");
      return false;
    }
    const auto paths = paste ? QStringList{} : localPaths(input);
    if (!paste && paths.empty())
      return false;
    const auto available = kImagesPerInput - imageCount(attachments());
    if (available <= 0 || paths.size() > kImagesPerInput) {
      Feedback = tooMany();
      return false;
    }
    resetActions();
    Feedback.clear();
    Current = Page::Image;
    Picture = std::make_shared<ImagePreview>();
    Picture->Project = ProjectId;
    Picture->Side = isSide();
    Picture->Session = isSide() ? SideId : SessionId;
    Back = [this, input, back] { addImages(input, back); };
    const std::weak_ptr<ImagePreview> pending = Picture;
    auto *load = new QFutureWatcher<Batch>(this);
    const int count = static_cast<int>(paths.size());
    if (count > 1) {
      Picture->Progress = QString("  1/%1").arg(count);
      connect(load, &QFutureWatcher<Batch>::progressValueChanged, this,
              [this, pending, count](int current) {
                if (current <= 1 || Current != Page::Image || !Picture ||
                    pending.lock() != Picture)
                  return;
                Picture->Progress = QString("  %1/%2").arg(current).arg(count);
                Screen.PostEvent(Event::Custom);
              });
    }
    connect(
        load, &QFutureWatcher<Batch>::finished, this, [this, pending, load] {
          load->deleteLater();
          if (Current != Page::Image || !Picture || pending.lock() != Picture)
            return;
          auto result = load->result();
          if (result.Error.isEmpty() && !result.Files.isEmpty()) {
            Picture->Files = std::move(result.Files);
            selectImage(0);
          } else {
            auto back = Back;
            back();
            Feedback = result.Error.isEmpty() ? unavailable() : result.Error;
          }
          Screen.PostEvent(Event::Custom);
        });
    load->setFuture(
        QtConcurrent::run(imageDecodePool(), [paths, pending, paste, available,
                                              count](QPromise<Batch> &promise) {
          Batch result;
          if (paste && !pending.expired()) {
            auto png = clipboardImage();
            if (png.isEmpty())
              result.Error = TerminalText::tr(
                  "No clipboard image available. Choose a file with F3.");
            else
              result.Files.append(
                  {guiText("neverd::harness::ComposerImages", "Screenshot"),
                   std::move(png)});
            promise.addResult(std::move(result));
            return;
          }
          promise.setProgressRange(0, count);
          int current = 0;
          for (const auto &path : paths) {
            if (pending.expired())
              break;
            promise.setProgressValue(++current);
            auto png = imageFilePng(QUrl::fromLocalFile(path), result.Error);
            if (png.isEmpty())
              break;
            if (std::none_of(
                    result.Files.cbegin(), result.Files.cend(),
                    [&](const PictureFile &item) { return item.Png == png; }))
              result.Files.append({QFileInfo(path).fileName(), std::move(png)});
            if (result.Files.size() > available) {
              result.Error = tooMany();
              break;
            }
          }
          promise.addResult(std::move(result));
        }));
    return false;
  };
  edit(guiText("AttachmentButton", "Add images") + "  ·  " +
           TerminalText::tr("One absolute file path per line"),
       initial, start);
  PasteImage = [start] { start({}, true); };
  FieldPath = PathKind::File;
  Back = std::move(back);
  if (preview && !initial.isEmpty())
    start(initial);
}

void WorkspaceScreen::viewImage(const QVariantMap &row, bool draft, Action back,
                                bool queued) {
  resetActions();
  Current = Page::Image;
  Back = std::move(back);
  Picture = std::make_shared<ImagePreview>();
  Picture->Project = ProjectId;
  Picture->Side = isSide();
  Picture->Session = isSide() ? SideId : SessionId;
  Picture->Reference = row;
  Picture->From = draft    ? ImagePreview::Origin::Draft
                  : queued ? ImagePreview::Origin::Queue
                           : ImagePreview::Origin::History;
  Picture->Files.append({field(row, "title"), {}});
  selectImage(0);
}

void WorkspaceScreen::selectImage(int index) {
  // Coalesce rapid navigation. At most one full-size decode per open preview,
  // and a late result can never replace a newer preview or a closed one.
  auto &view = *Picture;
  view.Index = index;
  if (view.Reading)
    return;
  view.Reading = true;
  view.Drag.reset();
  view.Original = {};
  view.Pixels = {};
  view.Zoom = 1;
  view.Offset = {};
  const std::weak_ptr<ImagePreview> pending = Picture;
  auto *load = new QFutureWatcher<Decoded>(this);
  connect(load, &QFutureWatcher<Decoded>::finished, this,
          [this, pending, index, load] {
            load->deleteLater();
            if (Current != Page::Image || !Picture || pending.lock() != Picture)
              return;
            Picture->Reading = false;
            if (Picture->Index != index) {
              selectImage(Picture->Index);
              return;
            }
            auto result = load->result();
            Picture->Original = std::move(result.Image);
            Picture->Files[index].Png = std::move(result.Png);
            Screen.PostEvent(Event::Custom);
          });
  load->setFuture(QtConcurrent::run(
      imageDecodePool(),
      [pending, root = field(Client.activeProject(), "imageRoot"),
       reference = view.Reference, png = view.Files.at(index).Png] {
        Decoded result;
        if (!pending.expired()) {
          result.Png =
              reference.isEmpty() ? png : storedImagePng(root, reference);
          if (!result.Png.isEmpty() && !pending.expired())
            result.Image = QImage::fromData(result.Png, "PNG");
        }
        return result;
      }));
}

Element WorkspaceScreen::imageView(int width, int height) {
  using namespace ftxui;
  auto &picture = *Picture;
  if (picture.Files.empty())
    return text((guiText("AttachmentButton", "Add images…") + picture.Progress)
                    .toStdString()) |
           center | flex;
  if (picture.Reading)
    return text(guiText("PathDialog", "Loading…").toStdString()) | center |
           flex;
  const auto &file = picture.Files.at(picture.Index);
  if (picture.Original.isNull())
    return paragraph(plain(file.Name + "  ·  " + unavailable()).toStdString()) |
           center | flex;
  const auto &image = picture.Original;
  const auto head =
      (picture.Files.size() > 1
           ? QString("%1/%2  ").arg(picture.Index + 1).arg(picture.Files.size())
           : QString{}) +
      file.Name;
  const auto info = QString("%1×%2  ·  %3×")
                        .arg(image.width())
                        .arg(image.height())
                        .arg(picture.Zoom);
  picture.layout(QSize(std::max(1, width), std::max(1, height - 1) * 2));
  return vbox({hbox({text(" "),
                     text(plain(head).toStdString()) | bold |
                         color(palette::Accent) | xflex,
                     text("  " + info.toStdString() + " ") |
                         color(palette::Muted)}),
               std::make_shared<Raster>(picture.Pixels) | flex |
                   reflect(picture.Bounds)}) |
         flex;
}

bool WorkspaceScreen::dragImage(const ftxui::Mouse &mouse) {
  using ftxui::Mouse;
  if (!Picture || Current != Page::Image || Guide)
    return false;
  auto &view = *Picture;
  if (view.Zoom == 1 || mouse.button != Mouse::Left) {
    view.Drag.reset();
    return false;
  }
  // A character cell contains two vertical samples.
  const QPoint point(mouse.x, 2 * mouse.y);
  if (mouse.motion == Mouse::Pressed && view.Bounds.Contain(mouse.x, mouse.y)) {
    view.Drag = point;
    return true;
  }
  if (!view.Drag)
    return false;
  view.Offset += *view.Drag - point;
  view.Pixels = {};
  if (mouse.motion == Mouse::Released)
    view.Drag.reset();
  else
    view.Drag = point;
  return true;
}

QString WorkspaceScreen::imageHint(int width) const {
  using Origin = ImagePreview::Origin;
  const auto &picture = *Picture;
  QString action;
  if (picture.From == Origin::Draft && !picture.Reading)
    action = "D " + guiText("ImageStrip", "Remove image");
  else if (!picture.Original.isNull()) {
    if (picture.From == Origin::Local)
      action = "Y " + guiText("AttachmentButton", "Add images");
    if (picture.From == Origin::History)
      action = "A " + guiText("ImageStrip", "Attach again");
  }
  // Keep cancel and the explicit action visible on narrow terminals, even
  // with long translated labels. Never crop a key hint halfway through.
  QStringList keys;
  if (!action.isEmpty())
    keys << (columns(action) + 6 <= width ? action : action.left(1));
  const auto close = "Esc " + guiText("ImageStrip", "Close");
  keys << (columns(close) + columns(keys.join("   ")) + 3 <= width ? close
                                                                   : "Esc");
  auto append = [&](const QString &hint) {
    if (columns(keys.join("   ")) + columns(hint) + 3 <= width)
      keys << hint;
  };
  if (picture.Files.size() > 1)
    append("N/P");
  if (!picture.Original.isNull()) {
    append("+/−");
    append("0 " + guiText("ImageStrip", "Fit"));
    append("←↑↓→");
  }
  return keys.join("   ");
}

void WorkspaceScreen::handleImage(const Event &event) {
  using Origin = ImagePreview::Origin;
  auto picture = Picture;
  if (!picture || picture->Files.isEmpty())
    return;
  auto &view = *picture;
  const int count = static_cast<int>(view.Files.size());
  if (count > 1 && (event == Event::n || event == Event::N))
    return selectImage((view.Index + 1) % count);
  if (count > 1 && (event == Event::p || event == Event::P))
    return selectImage((view.Index + count - 1) % count);
  if (view.Reading)
    return;
  const bool remove =
      view.From == Origin::Draft && (event == Event::d || event == Event::D);
  const bool attach = (view.From == Origin::Local &&
                       (event == Event::y || event == Event::Y)) ||
                      (view.From == Origin::History &&
                       (event == Event::a || event == Event::A));
  if (!remove && (!attach || view.Original.isNull())) {
    if (view.Original.isNull())
      return;
    if (event.input() == "+" || event.input() == "=") {
      if (view.Zoom < 8) {
        view.Zoom *= 2;
        view.Offset *= 2;
      }
    } else if (event.input() == "-") {
      if (view.Zoom > 1) {
        view.Zoom /= 2;
        view.Offset /= 2;
      }
    } else if (event.input() == "0") {
      view.Zoom = 1;
      view.Offset = {};
    } else if (event == Event::ArrowUp)
      view.Offset.ry() -= 4;
    else if (event == Event::ArrowDown)
      view.Offset.ry() += 4;
    else if (event == Event::ArrowLeft)
      view.Offset.rx() -= 4;
    else if (event == Event::ArrowRight)
      view.Offset.rx() += 4;
    else
      return;
    view.Pixels = {};
    return;
  }
  if (!Client.connected() || Ticket)
    return;
  if (view.Project != Client.activeId() || view.Side != isSide() ||
      view.Session !=
          (isSide() ? SideId : field(Client.activeProject(), "sessionId"))) {
    chat();
    Feedback = guiText(
        "neverd::harness::HarnessController",
        "The destination conversation changed. Attach the image again.");
    return;
  }
  if (remove) {
    const auto index = attachments().indexOf(view.Reference);
    if (index >= 0)
      Client.removeContext(static_cast<int>(index), view.Side);
  } else {
    if (imageCount(attachments()) + view.Files.size() > kImagesPerInput) {
      Feedback = tooMany();
      return;
    }
    saveDraft();
    for (const auto &file : view.Files)
      if (!Client.attachImage(view.Project, view.Session, view.Side, file.Name,
                              QString::fromLatin1(file.Png.toBase64())))
        return;
  }
  chat();
}
} // namespace neverd::harness::terminal
