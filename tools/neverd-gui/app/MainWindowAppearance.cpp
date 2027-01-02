//===- MainWindowAppearance.cpp - Workbench appearance settings -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Let the user compare the listing before applying a theme or font.
//===----------------------------------------------------------------------===//
#include "../Config.h"
#include "../ResourceLimits.h"
#include "CodeView.h"
#include "DesktopFonts.h"
#include "DevicePixels.h"
#include "DisassemblyView.h"
#include "IconLabel.h"
#include "Icons.h"
#include "ListingView.h"
#include "MainWindow.h"
#include "SettingsKeys.h"
#include "ThemePalette.h"
#include "UpdateSettings.h"
#include "WorkbenchStyle.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFontDialog>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpacerItem>
#include <QSpinBox>
#include <QStyleHints>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace neverd::gui {
namespace {
namespace config = ::neverd::limits::gui_config;
constexpr char OpcodeBytesKey[] = "listing/opcodeBytes";

Theme::Choice selectedTheme(const QComboBox &combo) {
  return static_cast<Theme::Choice>(combo.currentData().toInt());
}

// Use a fixed, local example even with no file open. Changing a preview
// never writes a preference, changes the worker's listing or reloads it.
class ListingSample final : public QWidget {
public:
  ListingSample(const ListingView &listing, QWidget *parent)
      : QWidget(parent), prefixes_(listing.showsPrefixes()),
        bytes_(listing.opcodeBytes()) {
    setObjectName(QStringLiteral("appearancePreview"));
    setAccessibleName(MainWindow::tr("Appearance preview"));
    setLayoutDirection(Qt::LeftToRight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged,
            this, qOverload<>(&QWidget::update));
    connect(&Theme::instance(), &Theme::changed, this,
            qOverload<>(&QWidget::update));
  }

  void followTheme(QComboBox &combo) {
    themes_ = &combo;
    combo.view()->installEventFilter(this);
    connect(&combo, &QComboBox::highlighted, this,
            qOverload<>(&QWidget::update));
    connect(&combo, &QComboBox::currentIndexChanged, this,
            qOverload<>(&QWidget::update));
  }

  void setCodeFont(const QFont &font) {
    codeFont_ = Theme::withWorkbenchMetrics(font);
    update();
  }

  void setColumns(bool prefixes, int bytes) {
    prefixes_ = prefixes;
    bytes_ = bytes;
    update();
  }

  /// Shows instructions of the open file's architecture; x86 when none.
  void setArchitecture(const QString &architecture) {
    architecture_ = architecture.toLower();
    update();
  }

  QSize sizeHint() const override {
    // Leave room to see even the last step of the byte spin box. Use
    // the normal face: trying a large font must not resize the dialog.
    const QFontMetricsF metrics(Theme::defaultCodeFont());
    constexpr int padding = 2 * config::kWorkbenchStyleDialogSpacing;
    const qreal width =
        metrics.horizontalAdvance(QStringLiteral("…1000  ")) +
        byteCells(::neverd::limits::gui::kMainWindowMaxOpcodeBytes) *
            metrics.horizontalAdvance(QLatin1Char(' ')) +
        metrics.horizontalAdvance(longestInstruction());
    return {std::max(config::kMainWindowInputDialogWidth,
                     int(std::ceil(width)) + padding),
            4 * int(std::ceil(metrics.lineSpacing())) + padding};
  }

protected:
  bool eventFilter(QObject *object, QEvent *event) override {
    // Escape and outside clicks hide the list without changing the index.
    if (event->type() == QEvent::Hide)
      update();
    return QWidget::eventFilter(object, event);
  }

  void paintEvent(QPaintEvent *) override {
    const auto mode = resolveTheme(previewChoice(), Theme::instance().mode());
    const auto color = [mode](ColorRole role) { return viewColor(mode, role); };
    using Role = ColorRole;
    QPainter painter(this);
    painter.setFont(codeFont_);
    // Draw punctuation on the same side as ListingView in every locale.
    painter.setLayoutDirection(Qt::LeftToRight);
    const QFontMetricsF metrics(codeFont_);
    const int rowHeight = int(std::ceil(metrics.lineSpacing()));
    const int inset = config::kWorkbenchStyleDialogSpacing;
    // The sample and its host can be the same paper in high contrast.
    DeviceBox surface{color(Role::ListingBackground),
                      Theme::instance().chrome("Border")};
    surface.radius = config::kWorkbenchStyleCardRadius;
    paintDeviceBox(painter, rect(), surface);

    // A wider font shows fewer rows at its true size; center the current
    // line and prefer the operands to an address cut off mid-column.
    const int edge = inset / 2;
    const auto lines = rect().adjusted(edge, edge, -edge, -edge);
    const int visible = std::clamp(lines.height() / rowHeight, 1, 4);
    const int first = 2 - visible / 2;
    const int y = (height() - visible * rowHeight) / 2;
    const int top = y - first * rowHeight;
    painter.setClipRect(
        lines.intersected(QRect(0, y, width(), visible * rowHeight)));
    const auto current =
        lines.intersected(QRect(0, top + 2 * rowHeight, width(), rowHeight));
    paintDeviceBox(painter, current,
                   DeviceBox{color(Role::ListingCurrentLine),
                             color(Role::ListingCurrentLineBorder)});
    // Give the instruction first claim on the row. As in the listing,
    // short instructions still reserve the chosen byte column. Don't let
    // the padding crowd out the changing end of the address.
    const auto instruction = longestInstruction();
    const int available = width() - 2 * inset;
    const qreal room = available - metrics.horizontalAdvance(instruction);
    const qreal space = metrics.horizontalAdvance(QLatin1Char(' '));
    const qreal byteRoom =
        prefixes_ ? room - metrics.horizontalAdvance(QStringLiteral("…00  "))
                  : room;
    int byteColumns = bytes_;
    while (byteColumns && byteCells(byteColumns) * space > byteRoom)
      --byteColumns;
    const int byteWidth = byteCells(byteColumns);
    const qreal prefixWidth = room - (byteWidth + 2) * space;
    const bool compact = room < 0;
    int ascent = int(std::ceil(metrics.ascent()));
    if (rowHeight > lines.height()) {
      // Center the visible glyphs, not the oversized line box. The comma
      // otherwise meets the current-line outline at the largest zoom.
      const auto shown = metrics.elidedText(instruction.simplified(),
                                            Qt::ElideRight, available);
      ascent = qRound(rowHeight / 2.0 -
                      metrics.tightBoundingRect(shown).center().y());
    }
    qreal x = 0;
    int baseline = 0;
    const auto write = [&](const QString &text, Role role,
                           bool selected = false) {
      const qreal advance = metrics.horizontalAdvance(text);
      QColor ink = color(role);
      if (selected) {
        painter.fillRect(QRectF(x, baseline - ascent, advance, rowHeight),
                         color(Role::ListingSelection));
        const QColor selectedText = color(Role::ListingSelectionText);
        if (selectedText.alpha())
          ink = selectedText;
      }
      painter.setPen(ink);
      painter.drawText(QPointF(x, baseline), text);
      x += advance;
    };
    const auto row = [&](int index, const QString &address,
                         const QString &bytes) {
      x = inset;
      baseline = top + index * rowHeight + ascent;
      if (prefixes_ && prefixWidth > 0) {
        const auto prefix =
            metrics.elidedText(address, Qt::ElideLeft, prefixWidth);
        if (!prefix.isEmpty())
          write(prefix + QStringLiteral("  "), Role::PrefixRegularFunction);
      }
      if (byteColumns) {
        auto shown = bytes.left(byteColumns * 3 - 1);
        if (shown.size() < bytes.size())
          shown += QLatin1Char('+');
        write(shown.leftJustified(byteWidth), Role::ListingOpcodeBytes);
      }
    };
    const bool arm = architecture_.startsWith(QLatin1String("aarch64")) ||
                     architecture_.startsWith(QLatin1String("arm64"));
    const bool arm32 = !arm && architecture_.startsWith(QLatin1String("arm"));
    if (arm || arm32) {
      struct Line {
        const char *address;
        const char *bytes;
        const char *mnemonic;
        const char *operands;
        Role flow;
      };
      const Line lines[] = {
          {".text:0000000100004000", "", "area:", "", Role::ListingCodeName},
          {arm ? ".text:0000000100004000" : ".text:00004000",
           arm ? "E0 03 01 AA" : "01 00 A0 E1",
           arm ? "  mov   " : "  mov   ", arm ? "x0, x1" : "r0, r1",
           Role::ListingMnemonic},
          {arm ? ".text:0000000100004004" : ".text:00004004",
           arm ? "00 7C 02 9B" : "91 00 02 E0",
           "  mul   ", arm ? "x0, x0, x2" : "r0, r1, r2",
           Role::ListingMnemonic},
          {arm ? ".text:0000000100004008" : ".text:00004008",
           arm ? "C0 03 5F D6" : "1E FF 2F E1", "  ret", "",
           Role::ListingFlowMnemonic},
      };
      for (int i = 0; i < 4; ++i) {
        row(i, QString::fromLatin1(lines[i].address),
            QString::fromLatin1(lines[i].bytes));
        write(QString::fromLatin1(lines[i].mnemonic), lines[i].flow);
        const QString operands = QString::fromLatin1(lines[i].operands);
        if (!operands.isEmpty())
          write(operands, Role::ListingRegister, i == 1);
      }
      return;
    }
    const auto operands = [&](const QString &source, bool selected) {
      // At the largest sizes even the instruction alone can be too wide.
      // Elide the operands together rather than cutting a glyph in half.
      if (compact) {
        const auto text = QStringLiteral("eax, ") + source;
        const auto shown =
            metrics.elidedText(text, Qt::ElideRight, width() - inset - x);
        if (shown != text) {
          write(shown, Role::ListingRegister, selected);
          return;
        }
      }
      write(QStringLiteral("eax"), Role::ListingRegister, selected);
      write(QStringLiteral(", "), Role::ListingPunctuation);
      write(source, Role::ListingRegister);
    };
    row(0, QStringLiteral(".text:00401000"), {});
    write(QStringLiteral("area:"), Role::ListingCodeName);
    row(1, QStringLiteral(".text:00401000"), QStringLiteral("89 F8"));
    write(compact ? QStringLiteral("mov  ") : QStringLiteral("  mov   "),
          Role::ListingMnemonic);
    operands(QStringLiteral("edi"), true);
    row(2, QStringLiteral(".text:00401002"), QStringLiteral("0F AF C6"));
    write(compact ? QStringLiteral("imul ") : QStringLiteral("  imul  "),
          Role::ListingMnemonic);
    operands(QStringLiteral("esi"), false);
    row(3, QStringLiteral(".text:00401005"), QStringLiteral("C3"));
    write(compact ? QStringLiteral("ret") : QStringLiteral("  ret"),
          Role::ListingFlowMnemonic);
  }

private:
  static QString longestInstruction() {
    return QStringLiteral("  imul  eax, esi");
  }

  static int byteCells(int count) { return count ? 3 * count + 1 : 0; }

  Theme::Choice previewChoice() const {
    if (!themes_)
      return Theme::instance().choice();
    const auto *list = themes_->view();
    if (list->isVisible() && list->currentIndex().isValid())
      return static_cast<Theme::Choice>(
          list->currentIndex().data(Qt::UserRole).toInt());
    return selectedTheme(*themes_);
  }

  QPointer<QComboBox> themes_;
  QFont codeFont_ = Theme::instance().codeFont();
  bool prefixes_;
  int bytes_;
  QString architecture_;
};

// A small version of the actual palette, including both token contrasts.
// Supply the same pixmap for the selected row: selection belongs to the row.
QIcon themeSwatch(Theme::Choice choice) {
  // System is a policy, not a second copy of the current palette.
  if (choice == Theme::Choice::System)
    return icon(QStringLiteral("computer"));
  const auto mode = resolveTheme(choice, Theme::instance().mode());
  QPixmap image(32, 32);
  image.fill(Qt::transparent);
  QPainter painter(&image);
  painter.setRenderHint(QPainter::Antialiasing);
  // Draw on the 16 px grid at 2x. The high-contrast preview and its
  // swatch use the same current-line outline.
  painter.scale(2, 2);
  const auto line = viewColor(mode, ColorRole::ListingCurrentLineBorder);
  painter.setPen(
      QPen(line.alpha() ? line : Theme::instance().chrome("ButtonBorder"), 1));
  painter.setBrush(viewColor(mode, ColorRole::ListingBackground));
  painter.drawRoundedRect(QRectF(1.5, 1.5, 13, 13), 2, 2);
  painter.fillRect(4, 5, 8, 2, viewColor(mode, ColorRole::ListingMnemonic));
  painter.fillRect(4, 9, 5, 2, viewColor(mode, ColorRole::ListingCodeName));
  painter.end();
  QIcon icon(image);
  icon.addPixmap(image, QIcon::Selected);
  return icon;
}

QComboBox *themeSelector(QFormLayout &form, ListingSample &sample) {
  auto *combo = new QComboBox(form.parentWidget());
  combo->setObjectName(QStringLiteral("appearanceTheme"));
  const auto add = [&](Theme::Choice choice, const QString &name) {
    combo->addItem(themeSwatch(choice), name, int(choice));
  };
  add(Theme::Choice::Dark, MainWindow::tr("Dark (Visual Studio Code Dark+)"));
  add(Theme::Choice::Light,
      MainWindow::tr("Light (Visual Studio Code Light+)"));
  add(Theme::Choice::HighContrastDark,
      MainWindow::tr("Dark High Contrast (Visual Studio Code)"));
  add(Theme::Choice::HighContrastLight,
      MainWindow::tr("Light High Contrast (Visual Studio Code)"));
  add(Theme::Choice::System, MainWindow::tr("System (follows the desktop)"));
  combo->setCurrentIndex(combo->findData(int(Theme::instance().choice())));
  form.addRow(MainWindow::tr("Theme:"), combo);
  sample.followTheme(*combo);
  return combo;
}

// Space related settings more closely than sections. The headings are
// labels, not extra stops in the keyboard path through the dialog.
QVBoxLayout *optionSection(QWidget &parent, const QString &glyph,
                           const QString &title) {
  auto *section = new QVBoxLayout;
  section->setSpacing(config::kWorkbenchStyleDialogSpacing);
  auto *heading = new QHBoxLayout;
  auto *label = new QLabel(title, &parent);
  label->setFont(fonts::emphasized(label->font()));
  heading->addWidget(new IconLabel(icon(glyph), &parent));
  heading->addWidget(label, 1);
  section->addLayout(heading);
  return section;
}

QDialogButtonBox *addButtons(QDialog &dialog, QVBoxLayout &layout) {
  auto *buttons = new QDialogButtonBox(
      QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
  layout.addWidget(buttons);
  QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog,
                   &QDialog::accept);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog,
                   &QDialog::reject);
  return buttons;
}
} // namespace

void MainWindow::chooseFont() {
  QFontDialog dialog(commandWindow());
  dialog.setOptions(QFontDialog::MonospacedFonts |
                    QFontDialog::DontUseNativeDialog);
  for (auto *list :
       dialog.findChildren<QAbstractItemView *>(Qt::FindDirectChildrenOnly))
    list->setProperty("readPanel", true);
  for (auto *group :
       dialog.findChildren<QGroupBox *>(Qt::FindDirectChildrenOnly)) {
    group->setProperty("optionSection", true);
    if (auto *layout = group->layout())
      layout->setContentsMargins(0, 0, 0, 0);
  }
  // The initial font populates the list. Filter it before that happens.
  dialog.setCurrentFont(Theme::instance().codeFont());
  dialog.setWindowTitle(tr("Code font"));
  // Keep Qt's writing-system sample and insert the listing immediately
  // before the buttons, without depending on private object names or row IDs.
  auto *grid = qobject_cast<QGridLayout *>(dialog.layout());
  auto *buttons = dialog.findChild<QDialogButtonBox *>();
  if (grid && buttons && grid->indexOf(buttons) >= 0) {
    auto *restore = buttons->addButton(QDialogButtonBox::RestoreDefaults);
    connect(restore, &QPushButton::clicked, &dialog,
            [&dialog] { dialog.setCurrentFont(Theme::defaultCodeFont()); });
    const int originalHeight = grid->sizeHint().height();
    auto *sample = new ListingSample(*disassembly_->listing(), &dialog);
    if (session_.loaded())
      sample->setArchitecture(session_.architecture());
    // Keep room for the style name and Qt's own writing-system sample
    // when the picker is narrowed.
    sample->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
    const int row = grid->rowCount();
    grid->removeWidget(buttons);
    // Qt packs the font fields against the lists below them.
    grid->setVerticalSpacing(config::kWorkbenchStyleDialogSpacing / 2);
    auto *preview =
        optionSection(dialog, QStringLiteral("font"), sample->accessibleName());
    preview->addWidget(sample);
    grid->addLayout(preview, row, 0, 1, -1);
    grid->setRowMinimumHeight(row + 1, config::kWorkbenchStyleDialogSpacing);
    grid->addItem(resetCommandRow(*buttons, *restore), row + 2, 0, 1, -1);
    // Grow by the actual extra height so the lists keep their visible rows.
    const int extraHeight = grid->sizeHint().height() - originalHeight;
    dialog.resize(config::kWorkbenchStyleFontDialogSize +
                  QSize(0, extraHeight));
    connect(&dialog, &QFontDialog::currentFontChanged, sample,
            &ListingSample::setCodeFont);
  }
  if (dialog.exec() == QDialog::Accepted)
    Theme::instance().setCodeFont(dialog.selectedFont());
}

void MainWindow::chooseTheme() {
  QDialog dialog(commandWindow());
  dialog.setWindowTitle(tr("Colors"));
  auto *layout = new QVBoxLayout(&dialog);
  layout->setSpacing(config::kWorkbenchStyleDialogMargin);
  // Keep the sample above the popup in both theme pickers.
  auto *sample = new ListingSample(*disassembly_->listing(), &dialog);
  if (session_.loaded())
    sample->setArchitecture(session_.architecture());
  auto *preview =
      optionSection(dialog, QStringLiteral("colors"), sample->accessibleName());
  preview->addWidget(sample);
  layout->addLayout(preview);
  auto *form = new QFormLayout;
  layout->addLayout(form);
  auto *theme = themeSelector(*form, *sample);
  addButtons(dialog, *layout);
  if (dialog.exec() == QDialog::Accepted)
    Theme::instance().setChoice(selectedTheme(*theme));
}

void MainWindow::showOptions() {
  QDialog dialog(commandWindow());
  dialog.setWindowTitle(tr("General options"));
  auto *layout = new QVBoxLayout(&dialog);
  constexpr int margin = config::kWorkbenchStyleDialogMargin;
  layout->setContentsMargins(0, margin, 0, margin);
  layout->setSpacing(margin);
  layout->setSizeConstraint(QLayout::SetMinimumSize);
  // Keep the commands in reach even when the screen is shorter than the
  // four sections. Only the form scrolls, with no extra frame or tab stop.
  auto *scroll = new QScrollArea(&dialog);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setBackgroundRole(QPalette::Window);
  scroll->setFocusPolicy(Qt::NoFocus);
  scroll->setWidgetResizable(true);
  layout->addWidget(scroll);
  auto *page = new QWidget(scroll);
  // The scroll bar borrows the trailing margin, never the width of a
  // field. Let the box layout mirror both insets with the dialog.
  auto *row = new QHBoxLayout(page);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(0);
  row->addSpacing(margin);
  auto *form = new QFormLayout;
  row->addLayout(form, 1);
  auto *edge = new QSpacerItem(margin, 0, QSizePolicy::Fixed);
  row->addSpacerItem(edge);
  auto *bar = scroll->verticalScrollBar();
  connect(bar, &QScrollBar::rangeChanged, page,
          [row, edge, bar](int low, int high) {
            const int width = low < high ? bar->sizeHint().width() : 0;
            edge->changeSize(std::max(0, margin - width), 0,
                             QSizePolicy::Fixed);
            row->invalidate();
          });
  // Share the label column across sections, including after a font or
  // layout-direction change. Section headings span the whole form.
  form->setContentsMargins(0, 0, 0, 0);
  form->setSpacing(config::kWorkbenchStyleDialogSpacing);
  const auto section = [&](const QString &glyph, const QString &title) {
    auto *heading = optionSection(*page, glyph, title);
    if (form->rowCount())
      heading->setContentsMargins(
          0, layout->spacing() - form->verticalSpacing(), 0, 0);
    form->addRow(heading);
  };
  section(QStringLiteral("options"), tr("Appearance"));
  auto *sample = new ListingSample(*disassembly_->listing(), page);
  if (session_.loaded())
    sample->setArchitecture(session_.architecture());
  form->addRow(sample);
  auto *theme = themeSelector(*form, *sample);

  auto *bytes = new QSpinBox(page);
  bytes->setRange(0, ::neverd::limits::gui::kMainWindowMaxOpcodeBytes);
  bytes->setValue(disassembly_->listing()->opcodeBytes());
  auto *label = new QLabel(tr("Number of opcode bytes:"), page);
  label->setBuddy(bytes);
  auto *prefixes =
      new QCheckBox(tr("Show segment:address line prefixes"), page);
  prefixes->setObjectName(QStringLiteral("optionsShowPrefixes"));
  prefixes->setChecked(disassembly_->listing()->showsPrefixes());
  auto *columns = new QHBoxLayout;
  columns->setSpacing(config::kWorkbenchStyleDialogMargin);
  columns->addWidget(bytes);
  columns->addWidget(prefixes, 1);
  form->addRow(label, columns);
  const auto updateSample = [=] {
    sample->setColumns(prefixes->isChecked(), bytes->value());
  };
  connect(prefixes, &QCheckBox::toggled, sample, updateSample);
  connect(bytes, &QSpinBox::valueChanged, sample, updateSample);

  section(QStringLiteral("pseudocode"), tr("Pseudocode"));
  auto *assembly = new QComboBox(page);
  assembly->setObjectName(QStringLiteral("optionsInlineAssembly"));
  assembly->addItem(tr("Auto"), QStringLiteral("auto"));
  assembly->addItem(QStringLiteral("Intel"), QStringLiteral("intel"));
  assembly->addItem(QStringLiteral("AT&T"), QStringLiteral("att"));
  assembly->setCurrentIndex(
      assembly->findData(SourceDefaults::assemblySyntax()));
  assembly->setToolTip(tr("F5 pseudocode only. Auto uses Intel for PE/COFF and "
                          "raw images, AT&T for ELF and Mach-O. Disassembly "
                          "and patch assembly are unchanged."));
  form->addRow(tr("x86/x64 inline assembly:"), assembly);
  auto *symbolic =
      new QCheckBox(tr("Symbolic simplification for every function"), page);
  symbolic->setObjectName(QStringLiteral("optionsSymbolicEvery"));
  symbolic->setChecked(SourceDefaults::instance().symbolic());
  form->addRow(symbolic);
  // What each start begins with; the pseudocode windows' Fast toggle changes
  // the mode for the session.
  auto *fast = new QCheckBox(tr("Start in fast pseudocode"), page);
  fast->setObjectName(QStringLiteral("optionsFastPseudocode"));
  fast->setToolTip(tr("Each start of the workbench shows fast pseudocode in "
                      "the pseudocode windows; their Fast button changes it "
                      "until the workbench closes"));
  fast->setChecked(SourceDefaults::startsFast());
  form->addRow(fast);

  section(QStringLiteral("open"), tr("Opening files"));
  auto *signatures = new QCheckBox(
      tr("Automatically apply bundled signatures when opening a file"), page);
  signatures->setObjectName(QStringLiteral("optionsAutoSignatures"));
  signatures->setToolTip(
      tr("Match signatures from the signature folder beside the executable."));
  signatures->setChecked(QSettings().value(settings::AutoSignatures).toBool());
  form->addRow(signatures);
  auto *newInstance =
      new QCheckBox(tr("Open other files in a new instance"), page);
  newInstance->setObjectName(QStringLiteral("optionsOpenInNewInstance"));
  newInstance->setToolTip(tr("With a file open, File > Open, a recent file and "
                             "a dropped file start a new instance instead of "
                             "replacing it"));
  newInstance->setChecked(
      QSettings().value(settings::OpenInNewInstance, true).toBool());
  form->addRow(newInstance);

  section(QStringLiteral("sync"), tr("Updates"));
  auto *autoCheck = new QCheckBox(tr("Check for updates on startup"), page);
  autoCheck->setObjectName(QStringLiteral("optionsAutoCheckUpdates"));
  autoCheck->setToolTip(
      tr("Check only; NeverD never downloads an update in the background."));
  autoCheck->setChecked(autoCheckUpdates());
  form->addRow(autoCheck);
  auto *channel = new QComboBox(page);
  channel->setObjectName(QStringLiteral("optionsUpdateChannel"));
  channel->addItem(tr("Stable"), QStringLiteral("stable"));
  channel->addItem(tr("Nightly"), QStringLiteral("nightly"));
  channel->setCurrentIndex(channel->findData(QString::fromLatin1(
      neverd::update::channelName(updateChannel()).data())));
  form->addRow(tr("Update channel:"), channel);

  scroll->setWidget(page);
  addButtons(dialog, *layout)->setContentsMargins(margin, 0, margin, 0);

  // QScrollArea caps its preferred height even on a large desktop.
  // Measure the complete form, including both insets, before scrolling.
  dialog.ensurePolished();
  const QSize chrome = dialog.sizeHint() - scroll->sizeHint();
  const QSize preferred = chrome + form->sizeHint() + QSize(2 * margin, 0);
  // A scroll area otherwise reports a minimum width of just a few icons.
  // Keep a complete row in view unless the desktop itself is narrower.
  const QSize available = dialog.screen()->availableSize();
  const QSize minimum(form->minimumSize().width() + 2 * margin,
                      sample->sizeHint().height() + theme->sizeHint().height() +
                          form->verticalSpacing());
  scroll->setMinimumSize(minimum.boundedTo(available - chrome));
  dialog.resize(preferred.boundedTo(available));
  if (dialog.exec() != QDialog::Accepted)
    return;
  QSettings().setValue(OpcodeBytesKey, bytes->value());
  disassembly_->listing()->setOpcodeBytes(bytes->value());
  disassembly_->listing()->setShowPrefixes(prefixes->isChecked());
  Theme::instance().setChoice(selectedTheme(*theme));
  SourceDefaults::instance().setAssemblySyntax(
      assembly->currentData().toString());
  SourceDefaults::instance().setSymbolic(symbolic->isChecked());
  SourceDefaults::instance().setStartsFast(fast->isChecked());
  QSettings().setValue(settings::AutoSignatures, signatures->isChecked());
  QSettings().setValue(settings::OpenInNewInstance, newInstance->isChecked());
  QSettings().setValue(settings::AutoCheckUpdates, autoCheck->isChecked());
  QSettings().setValue(settings::UpdateChannel, channel->currentData());
}

} // namespace neverd::gui
