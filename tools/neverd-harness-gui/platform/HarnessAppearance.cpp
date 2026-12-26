//===- HarnessAppearance.cpp - Standalone appearance settings -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The theme choice "system" follows the desktop as the workbench does: its
/// high contrast setting first, then its light or dark color scheme.
///
//===----------------------------------------------------------------------===//

#include "HarnessAppearance.h"

#include "DesktopContrast.h"
#include "DesktopFonts.h"
#include "FilterExcerpt.h"
#include "platform/AppearanceSettings.h"
#include "platform/Translation.h"
#include "platform/WorkbenchSettings.h"

#include <QFontMetricsF>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QScreen>
#include <QStyleHints>
#include <QTextLayout>

namespace neverd::harness {
namespace {
namespace platform = ::neverd::gui::platform;

using appearance::FirstPixelSize;
using appearance::LastPixelSize;

struct ColorEntry {
  const char *Name;
  const char *Values[4]; // Dark, Light, HighContrastDark, HighContrastLight.
};
constexpr ColorEntry ChromeColors[] = {
#define NEVERD_CHROME_COLOR(Name, Light, Dark, LightHighContrast,              \
                            DarkHighContrast)                                  \
  {#Name, {Dark, Light, DarkHighContrast, LightHighContrast}},
#include "ChromeColors.def"
};
constexpr ColorEntry ThemeColors[] = {
#define NEVERD_THEME_COLOR(Name, Light, Dark, LightHighContrast,               \
                           DarkHighContrast)                                   \
  {#Name, {Dark, Light, DarkHighContrast, LightHighContrast}},
#include "ThemeColors.def"
};

template <size_t Size>
QColor lookup(const ColorEntry (&table)[Size], const QString &name, int mode,
              const char *kind) {
  const int column = mode >= HarnessAppearance::Dark &&
                             mode <= HarnessAppearance::HighContrastLight
                         ? mode
                         : HarnessAppearance::Dark;
  for (const auto &entry : table)
    if (name == QLatin1String(entry.Name))
      return QColor(QLatin1String(entry.Values[column]));
  qWarning("Unknown Harness %s color: %s", kind, qPrintable(name));
  return {};
}
} // namespace

HarnessAppearance::HarnessAppearance(const QString &directory,
                                     const QFont &desktopFont, QObject *parent)
    : QObject(parent), Path(appearance::filePath(directory)),
      DesktopFont(desktopFont),
      PointsPerPixel(72.0 /
                     QGuiApplication::primaryScreen()->logicalDotsPerInchY()),
      Preferences(appearance::read(Path)) {
  connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this,
          [this] {
            if (Choice == QLatin1String("system"))
              showTheme();
          });
}

QVariantList HarnessAppearance::languages() const {
  QVariantList result;
#define NEVERD_LANGUAGE(Code, SelfName)                                        \
  result.append(QVariantMap{{"id", QStringLiteral(Code)},                      \
                            {"name", QString::fromUtf8(SelfName)}});
#include "Languages.def"
  return result;
}

QVariantList HarnessAppearance::sizes() const {
  QVariantList result;
  for (int px = FirstPixelSize; px <= LastPixelSize; ++px)
    result.append(px);
  return result;
}

// Keep controls at the workbench size, but preserve the reading column's
// 14-pixel minimum (including when coming from a 13-pixel desktop).
qreal HarnessAppearance::defaultConversationPoints() const {
  return qMax(DesktopFont.pointSizeF(), 14 * PointsPerPixel);
}

// Give the wider monospace face one logical pixel less than prose. Derive
// both from the desktop, never from another role's saved override.
qreal HarnessAppearance::defaultCodePoints() const {
  return defaultConversationPoints() - PointsPerPixel;
}

QVariantMap HarnessAppearance::defaults() const {
  const auto px = qRound(DesktopFont.pointSizeF() / PointsPerPixel);
  return {
      {"interfacePx", px},
      {"conversationPx", qRound(defaultConversationPoints() / PointsPerPixel)},
      {"codePx", qRound(defaultCodePoints() / PointsPerPixel)}};
}

qreal HarnessAppearance::points(const QString &key, qreal automatic) const {
  const int px = Preferences.value(key).toInt();
  return px ? px * PointsPerPixel : automatic;
}

int HarnessAppearance::adjustReadingSize(int step) {
  const int base = qRound(
      points("conversationPx", defaultConversationPoints()) / PointsPerPixel);
  const int offset = step ? qBound(FirstPixelSize - base, ReadingOffset + step,
                                   LastPixelSize - base)
                          : 0;
  if (ReadingOffset != offset) {
    emit readingSizeAboutToChange();
    ReadingOffset = offset;
    emit fontsChanged();
  }
  return base + ReadingOffset;
}

qreal HarnessAppearance::readingPoints(qreal base) const {
  // Clamp each role independently. Reset restores the exact desktop
  // size, which need not be a whole number of pixels.
  if (!ReadingOffset)
    return base;
  return qBound(FirstPixelSize * PointsPerPixel,
                base + ReadingOffset * PointsPerPixel,
                LastPixelSize * PointsPerPixel);
}

qreal HarnessAppearance::conversationPoints() const {
  return readingPoints(points("conversationPx", defaultConversationPoints()));
}

qreal HarnessAppearance::codePoints() const {
  return readingPoints(points("codePx", defaultCodePoints()));
}

void HarnessAppearance::updateFonts() {
  InterfaceFont = gui::fonts::withDesktopMetrics(DesktopFont, Language);
  InterfaceFont.setFamilies(gui::fonts::configureFallbacks(Language));
  InterfaceFont.setPointSizeF(points("interfacePx", DesktopFont.pointSizeF()));
  QGuiApplication::setFont(InterfaceFont);
  emit fontsChanged();
}

QString HarnessAppearance::save(const QVariantMap &values) {
  const auto object = QJsonObject::fromVariantMap(values);
  if (!appearance::valid(object))
    return tr("Invalid appearance settings.");
  if (object == QJsonObject::fromVariantMap(Preferences))
    return {};
  const auto bytes = QJsonDocument(object).toJson();
  QSaveFile file(Path);
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() ||
      !file.commit())
    return tr("Could not save appearance settings: %1").arg(file.errorString());
  const auto previous = Language;
  const bool readingChanged =
      values["conversationPx"] != Preferences["conversationPx"] ||
      values["codePx"] != Preferences["codePx"];
  const bool fontsChanged =
      readingChanged || values["interfacePx"] != Preferences["interfacePx"];
  if (readingChanged) {
    emit readingSizeAboutToChange();
    ReadingOffset = 0;
  }
  Preferences = object.toVariantMap();
  refresh();
  if (previous == Language && fontsChanged)
    updateFonts();
  emit preferencesChanged();
  return {};
}

void HarnessAppearance::refresh() {
  const auto language = appearance::language(Preferences);
  if (language != Language) {
    Language = installTranslations(language);
    updateFonts();
    QGuiApplication::setLayoutDirection(
        isRightToLeft(Language) ? Qt::RightToLeft : Qt::LeftToRight);
    emit languageChanged();
  }
  auto choice = Preferences.value("theme").toString();
  if (choice == "workbench")
    choice = workbenchTheme();
  if (choice != Choice) {
    Choice = choice;
    // Keep Qt's style hints in step with the selected Harness palette.
    // The system choice leaves the scheme to the desktop.
    auto *hints = QGuiApplication::styleHints();
    if (Choice == QLatin1String("system"))
      hints->unsetColorScheme();
    else
      hints->setColorScheme(Choice == QLatin1String("light") ||
                                    Choice == QLatin1String("hc-light")
                                ? Qt::ColorScheme::Light
                                : Qt::ColorScheme::Dark);
    showTheme();
  } else if (choice == "system")
    showTheme();
}

bool HarnessAppearance::rightToLeft() const { return isRightToLeft(Language); }

HarnessAppearance::Mode
HarnessAppearance::resolveTheme(const QString &choice) const {
  Mode mode = Dark;
  if (choice == QLatin1String("light"))
    mode = Light;
  else if (choice == QLatin1String("hc-dark"))
    mode = HighContrastDark;
  else if (choice == QLatin1String("hc-light"))
    mode = HighContrastLight;
  else if (choice == QLatin1String("system")) {
    const auto contrast = platform::desktopContrast();
    const auto scheme = QGuiApplication::styleHints()->colorScheme();
    if (contrast == platform::DesktopContrast::HighDark)
      mode = HighContrastDark;
    else if (contrast == platform::DesktopContrast::HighLight)
      mode = HighContrastLight;
    else if (scheme == Qt::ColorScheme::Unknown)
      mode = Shown;
    else
      mode = scheme == Qt::ColorScheme::Light ? Light : Dark;
  }
  return mode;
}

QVariantMap HarnessAppearance::previewTheme(const QString &choice) const {
  const auto mode =
      resolveTheme(choice == "workbench" ? workbenchTheme() : choice);
  return {
      {"mode", static_cast<int>(mode)},
      {"light", mode == Light || mode == HighContrastLight},
      {"highContrast", mode == HighContrastDark || mode == HighContrastLight}};
}

void HarnessAppearance::showTheme() {
  const auto mode = resolveTheme(Choice);
  if (mode == Shown && !Language.isEmpty() && property("shownOnce").toBool())
    return;
  setProperty("shownOnce", true);
  Shown = mode;
  emit themeChanged();
}

QString HarnessAppearance::filterExcerpt(const QString &text,
                                         const QStringList &words,
                                         const QFont &font, qreal width) const {
  // Cutting can change kerning and Arabic joining. If the shaped excerpt
  // overflows even by a fraction, Quick elides the middle again, hiding
  // the hit. Shrink only that cut, leaving exact fits alone.
  const QFontMetricsF metrics(font);
  for (qreal room = width; room > 0;) {
    const auto shown =
        gui::filterExcerpt(text, words, metrics, room, Qt::ElideMiddle);
    if (shown == text || shown.isEmpty())
      return shown;
    QTextLayout layout(shown, font);
    layout.beginLayout();
    const auto line = layout.createLine();
    layout.endLayout();
    const int excess = qCeil(line.naturalTextWidth() - width);
    if (excess <= 0)
      return shown;
    room -= excess;
  }
  return {};
}

QColor HarnessAppearance::chromeColor(const QString &name, int mode) const {
  return lookup(ChromeColors, name, mode, "chrome");
}

QColor HarnessAppearance::themeColor(const QString &name, int mode) const {
  return lookup(ThemeColors, name, mode, "theme");
}

} // namespace neverd::harness
