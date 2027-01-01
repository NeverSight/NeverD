//===- ExportDataDialog.cpp - Selected byte export -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read complete, revision-consistent ranges before copying or saving bytes.
//===----------------------------------------------------------------------===//

#include "ExportDataDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "BidiText.h"
#include "DiagnosticText.h"
#include "DialogReturnKey.h"
#include "IconLabel.h"
#include "Icons.h"
#include "KeepTranslated.h"
#include "Session.h"
#include "Theme.h"
#include "WorkbenchStyle.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSizePolicy>
#include <QStyle>
#include <QStyleOptionComboBox>
#include <QTextDocument>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace neverd::gui {
namespace {
enum Format { Hex, SpacedHex, String, HexArray, DecimalArray, Raw };

// Keep the format icons in the menu. An icon with zero size still shifts
// the closed label in Qt, clipping its first characters in mirrored layouts.
class FormatBox final : public QComboBox {
public:
  using QComboBox::QComboBox;

protected:
  void initStyleOption(QStyleOptionComboBox *option) const override {
    QComboBox::initStyleOption(option);
    option->currentIcon = QIcon();
  }
};
} // namespace

ExportDataDialog::ExportDataDialog(Session &session, Address first,
                                   Address last, QWidget *parent)
    : WrappingDialog(parent), SessionRef(session) {
  setObjectName(QStringLiteral("exportDataDialog"));
  setWindowIcon(icon(QStringLiteral("file_produce")));
  resize(::neverd::limits::gui_config::kExportDataDialogSize);
  setSizeGripEnabled(true);
  constexpr int gap =
      ::neverd::limits::gui_config::kWorkbenchStyleDialogSpacing;
  auto *layout = new QVBoxLayout(this);
  // Keep the preview in the outer layout. A separate expanding group
  // can take height from the wrapped form at the minimum width.
  layout->setSpacing(gap / 2);
  // Track the translated button row even when a resize immediately follows
  // a label change. WrappingDialog still owns the height at each width.
  layout->setHorizontalSizeConstraint(QLayout::SetMinimumSize);
  Form = new QFormLayout;
  Form->setVerticalSpacing(gap);
  Form->setHorizontalSpacing(gap + gap / 2);
  Form->setLabelAlignment(Qt::AlignLeading | Qt::AlignVCenter);
  Form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  Form->setRowWrapPolicy(QFormLayout::WrapLongRows);
  Start = new QLineEdit(hexAddress(first), this);
  Start->setObjectName(QStringLiteral("exportStart"));
  End = new QLineEdit(hexAddress(last), this);
  End->setObjectName(QStringLiteral("exportEnd"));
  Start->setLayoutDirection(Qt::LeftToRight);
  End->setLayoutDirection(Qt::LeftToRight);
  Format = new FormatBox(this);
  Format->setObjectName(QStringLiteral("exportFormat"));
  Format->setSizeAdjustPolicy(QComboBox::AdjustToContents);
  for (int i = Hex; i <= Raw; ++i)
    Format->addItem(QString());
  // Group the variants by representation without splitting up the list.
  Format->setItemIcon(Hex, rowIcon(QStringLiteral("operand_hex")));
  Format->setItemIcon(SpacedHex, Format->itemIcon(Hex));
  Format->setItemIcon(String, rowIcon(QStringLiteral("string_references")));
  Format->setItemIcon(HexArray, rowIcon(QStringLiteral("pseudocode")));
  Format->setItemIcon(DecimalArray, Format->itemIcon(HexArray));
  Format->setItemIcon(Raw, rowIcon(QStringLiteral("bytes")));
  // Do not reserve the popup's icon column in the field's size hint.
  constexpr int side =
      ::neverd::limits::gui_config::kWorkbenchStyleSmallIconSize;
  Format->setIconSize(QSize(0, 0));
  Format->view()->setIconSize(QSize(side, side));
  Start->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
  End->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
  Format->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
  const auto addField = [this](QWidget *field) {
    auto *label = new QLabel(this);
    label->setBuddy(field);
    Form->addRow(label, field);
    return label;
  };
  StartLabel = addField(Start);
  EndLabel = addField(End);
  FormatLabel = addField(Format);
  layout->addLayout(Form);

  // Keep the byte count or diagnostic closer to the preview than the form.
  layout->addSpacing(gap);
  auto *summary = new QHBoxLayout;
  summary->setSpacing(gap);
  Status = new QLabel(this);
  Status->setObjectName(QStringLiteral("exportStatus"));
  Status->setTextFormat(Qt::PlainText);
  Status->setTextInteractionFlags(Qt::TextSelectableByMouse);
  Status->setWordWrap(true);
  Status->setProperty("statusLine", true);
  StatusIcon = new IconLabel({}, this);
  summary->addWidget(StatusIcon, 0, Qt::AlignTop);
  summary->addWidget(Status, 1);
  layout->addLayout(summary);
  Preview = new QPlainTextEdit(this);
  Preview->setObjectName(QStringLiteral("exportPreview"));
  Preview->setReadOnly(true);
  Preview->setProperty("readPanel", true);
  Preview->document()->setDocumentMargin(0); // readPanel owns the inset.
  Preview->setTabChangesFocus(true);
  Preview->setLayoutDirection(Qt::LeftToRight);
  Preview->setFont(Theme::instance().codeFont());
  connect(&Theme::instance(), &Theme::changed, Preview,
          [this] { Preview->setFont(Theme::instance().codeFont()); });
  connect(Format, &QComboBox::currentTextChanged, Preview,
          &QWidget::setAccessibleName);
  layout->addWidget(Preview, 1);
  layout->addSpacing(gap);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
  Copy = buttons->addButton(QString(), QDialogButtonBox::ActionRole);
  Copy->setObjectName(QStringLiteral("exportCopy"));
  Save = buttons->addButton(QString(), QDialogButtonBox::ActionRole);
  Save->setObjectName(QStringLiteral("exportSave"));
  layout->addWidget(buttons);
  leaveWithoutDefaultButton(*this);
  showAsMainAction(*Copy);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(Copy, &QPushButton::clicked, this, [this] {
    if (Ready && Format->currentIndex() != Raw)
      QApplication::clipboard()->setText(QString::fromLatin1(formatted(Data)));
  });
  connect(Save, &QPushButton::clicked, this, [this] {
    const auto path = QFileDialog::getSaveFileName(
        this, tr("Export data"),
        Format->currentIndex() == Raw ? QStringLiteral("data.bin")
                                      : QStringLiteral("data.txt"));
    if (!path.isEmpty())
      saveToFile(path);
  });
  Debounce.setSingleShot(true);
  Debounce.setInterval(::neverd::limits::gui::kExportDataDebounceMs);
  connect(&Debounce, &QTimer::timeout, this, &ExportDataDialog::readRange);
  connect(Start, &QLineEdit::textChanged, this,
          &ExportDataDialog::scheduleRead);
  connect(End, &QLineEdit::textChanged, this, &ExportDataDialog::scheduleRead);
  connect(Format, &QComboBox::currentIndexChanged, this,
          &ExportDataDialog::updatePreview);
  connect(&session, &Session::unloaded, this, &QDialog::reject);
  connect(&session, &Session::revisionChanged, this,
          &ExportDataDialog::scheduleRead);
  scheduleRead();
  // Rename the existing choices in place. Replacing the selection would
  // discard a save result or reset the reader's position in the preview.
  keepTranslated(*this, [this] {
    setWindowTitle(tr("Export data"));
    StartLabel->setText(tr("Start address:"));
    EndLabel->setText(tr("End address (inclusive):"));
    FormatLabel->setText(tr("Format:"));
    Format->setItemText(Hex, tr("Hex string"));
    Format->setItemText(SpacedHex, tr("Spaced hex string"));
    Format->setItemText(String, tr("C string literal"));
    Format->setItemText(HexArray, tr("C byte array (hex)"));
    Format->setItemText(DecimalArray, tr("C byte array (decimal)"));
    Format->setItemText(Raw, tr("Raw bytes (file only)"));
    Copy->setText(tr("Copy"));
    Save->setText(tr("Save as..."));
    updateStatusText();
  });
}

bool ExportDataDialog::event(QEvent *event) {
  if (event->type() == QEvent::LayoutDirectionChange)
    alignLabels();
  if (event->type() == QEvent::Show || event->type() == QEvent::Resize ||
      event->type() == QEvent::LayoutRequest) {
    // Switch all three rows together. WrapLongRows alone can indent just
    // one address and shortchange the format by the column gap. Measure
    // the translated fields before WrappingDialog sets the height.
    const int labels =
        std::max({StartLabel->sizeHint().width(), EndLabel->sizeHint().width(),
                  FormatLabel->sizeHint().width()});
    const int fields =
        std::max({Start->sizeHint().width(), End->sizeHint().width(),
                  Format->sizeHint().width()});
    const int room =
        contentsRect().marginsRemoved(layout()->contentsMargins()).width();
    const auto wrap = labels + Form->horizontalSpacing() + fields > room
                          ? QFormLayout::WrapAllRows
                          : QFormLayout::WrapLongRows;
    if (Form->rowWrapPolicy() != wrap)
      Form->setRowWrapPolicy(wrap);
  }
  return WrappingDialog::event(event);
}

void ExportDataDialog::alignLabels() {
  // A caption in the opposite script otherwise paints into the column gap,
  // and a diagnostic can end up at the far edge from its glyph.
  const auto leading =
      QStyle::visualAlignment(layoutDirection(), Qt::AlignLeading);
  for (auto *label : {StartLabel, EndLabel, FormatLabel})
    label->setAlignment(leading | Qt::AlignVCenter);
  Status->setAlignment(leading | Qt::AlignTop);
}

void ExportDataDialog::setStatus(std::function<QString()> text,
                                 const QString &glyph, const QString &tone) {
  StatusText = std::move(text);
  StatusIcon->setIcon(icon(glyph));
  setStatusTone(*Status, tone);
  updateStatusText();
}

void ExportDataDialog::updateStatusText() {
  QString text = StatusText();
  if (Invalid == RangeError::First || Invalid == RangeError::Last) {
    const auto *label = Invalid == RangeError::First ? StartLabel : EndLabel;
    text.prepend(label->text() + u' ');
  }
  const auto mark = [&](QLineEdit *field, QLabel *label, RangeError bound) {
    const bool invalid = Invalid == bound || Invalid == RangeError::Both;
    setStatusTone(*label, invalid ? QStringLiteral("error") : QString());
    field->setAccessibleDescription(invalid ? text : QString());
  };
  mark(Start, StartLabel, RangeError::First);
  mark(End, EndLabel, RangeError::Last);
  setStatusMessage(*Status, *StatusIcon, text);
  alignLabels();
  Preview->setAccessibleDescription(text);
}

void ExportDataDialog::scheduleRead() {
  ++Serial;
  SessionRef.queries().unsubscribeOwner(this);
  Ready = false;
  Data.clear();
  Copy->setEnabled(false);
  Save->setEnabled(false);
  Preview->clear();
  Invalid = RangeError::None;
  setStatus(
      [this] {
        return Data.isEmpty()
                   ? tr("Reading bytes...")
                   : tr("Reading bytes: %1 / %2").arg(Data.size()).arg(Size);
      },
      QStringLiteral("refresh"));
  Debounce.start();
}

void ExportDataDialog::fail(std::function<QString()> message,
                            RangeError error) {
  Ready = false;
  Data.clear();
  Preview->clear();
  Copy->setEnabled(false);
  Save->setEnabled(false);
  Invalid = error;
  setStatus(std::move(message), QStringLiteral("message_critical"),
            error == RangeError::None ? QStringLiteral("error") : QString());
}

void ExportDataDialog::readRange() {
  const auto first = parseAddress(Start->text());
  const auto last = parseAddress(End->text());
  if (!first || !last || *last < *first) {
    fail([] { return tr("Enter a valid address range."); },
         !first && last   ? RangeError::First
         : first && !last ? RangeError::Last
                          : RangeError::Both);
    return;
  }
  if (*last - *first >= ::neverd::limits::gui::kExportDataMaxBytes) {
    fail(
        [] {
          return tr("Export takes at most %1 bytes; select a smaller range.")
              .arg(::neverd::limits::gui::kExportDataMaxBytes);
        },
        RangeError::Both);
    return;
  }
  First = *first;
  Size = qsizetype(*last - *first + 1);
  Epoch = SessionRef.epoch();
  Revision = SessionRef.revision();
  readNext();
}

void ExportDataDialog::readNext() {
  const auto serial = Serial;
  const Address address = First + Address(Data.size());
  const int count = int(std::min(Size - Data.size(),
                                 ::neverd::limits::gui::kExportDataChunkBytes));
  SessionRef.read(
      QStringLiteral("bytes"),
      {{"address", hexAddress(address)}, {"size", count}}, this,
      [this, serial, address, count](const QJsonObject &result) {
        if (serial != Serial || Epoch != SessionRef.epoch() ||
            Revision != SessionRef.revision())
          return;
        const QByteArray hex = result.value("data").toString().toLatin1();
        const bool validHex = std::all_of(hex.begin(), hex.end(), [](char c) {
          return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                 (c >= 'A' && c <= 'F');
        });
        if (addressValue(result.value("address")) != address ||
            result.value("bytes_read").toInt() != count ||
            hex.size() != count * 2 || !validHex ||
            result.value("encoding").toString() != QLatin1String("hex") ||
            result.value("mapping_status").toString() !=
                QLatin1String("mapped")) {
          fail([address] {
            return tr("Cannot read the complete range at %1. Nothing was "
                      "exported.")
                .arg(leftToRight(hexAddress(address)));
          });
          return;
        }
        Data.append(QByteArray::fromHex(hex));
        if (Data.size() < Size) {
          updateStatusText();
          readNext();
        } else {
          Ready = true;
          updatePreview();
        }
      },
      [this, serial](const QString &, const QString &message) {
        if (serial == Serial)
          fail([message] { return workerDiagnostic(message); });
      });
}

QByteArray ExportDataDialog::formatted(const QByteArray &data) const {
  const auto format = Format->currentIndex();
  if (format == Raw)
    return data;
  if (format == Hex || format == SpacedHex)
    return data.toHex(format == SpacedHex ? ' ' : '\0').toUpper();
  QByteArray text = format == String ? "\"" : "unsigned char data[] = { ";
  for (qsizetype i = 0; i < data.size(); ++i) {
    const auto byte = static_cast<unsigned char>(data[i]);
    if (format == String) {
      if (byte == '"' || byte == '\\')
        text += QByteArray("\\") + char(byte);
      else if (byte >= 0x20 && byte <= 0x7e)
        text += char(byte);
      else
        text += QByteArray("\\") +
                QByteArray::number(byte, 8).rightJustified(3, '0');
    } else {
      if (i)
        text += ", ";
      text += format == HexArray
                  ? QByteArray("0x") + QByteArray::number(byte, 16)
                                           .rightJustified(2, '0')
                                           .toUpper()
                  : QByteArray::number(byte);
    }
  }
  text += format == String ? "\"" : " };";
  return text;
}

void ExportDataDialog::updatePreview() {
  // The format owns the accent, even while the range is being checked.
  // Changing format must not clear a range error or enable either command.
  const bool raw = Format->currentIndex() == Raw;
  showAsMainAction(*Copy, !raw);
  showAsMainAction(*Save, raw);
  if (!Ready)
    return;
  const auto shown = Data.first(
      std::min(Data.size(), ::neverd::limits::gui::kExportDataPreviewBytes));
  Preview->setPlainText(
      QString::fromLatin1(raw ? shown.toHex(' ').toUpper() : formatted(shown)));
  setStatus(
      [this, count = shown.size()] {
        return Data.size() > count
                   ? tr("%1 bytes ready. Preview shows the first %2.")
                         .arg(Data.size())
                         .arg(count)
                   : tr("%1 bytes ready.").arg(Data.size());
      },
      QStringLiteral("bytes"), QStringLiteral("match"));
  Copy->setEnabled(!raw);
  Save->setEnabled(true);
}

bool ExportDataDialog::saveToFile(const QString &path) {
  if (!Ready || Epoch != SessionRef.epoch() ||
      Revision != SessionRef.revision())
    return false;
  QSaveFile file(path);
  const QByteArray output = formatted(Data);
  if (!file.open(QIODevice::WriteOnly) || file.write(output) != output.size() ||
      !file.commit()) {
    setStatus(
        [path, error = file.errorString()] {
          return tr("Could not save %1: %2").arg(leftToRight(path), error);
        },
        QStringLiteral("message_critical"), QStringLiteral("error"));
    return false;
  }
  setStatus(
      [this, path] {
        return tr("Saved %1 bytes to %2")
            .arg(Data.size())
            .arg(leftToRight(path));
      },
      QStringLiteral("signatures"));
  return true;
}
} // namespace neverd::gui
