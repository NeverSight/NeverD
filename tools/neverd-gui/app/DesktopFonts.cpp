//===- DesktopFonts.cpp - Shared desktop reading fonts --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Resolve reading metrics and script fallbacks without depending on Widgets.
//===----------------------------------------------------------------------===//

#include "DesktopFonts.h"

#include "../Config.h"

#include <QFontDatabase>
#include <QFontInfo>
#include <QGuiApplication>
#include <QScreen>
#include <algorithm>

namespace neverd::gui::fonts {

void loadBundled(const QString &resourcePrefix) {
  for (const auto *file :
       {"NotoSans.ttf", "JetBrainsMonoNL-Regular.ttf",
        "JetBrainsMonoNL-Medium.ttf", "JetBrainsMonoNL-Bold.ttf",
        "NotoSansArabic.ttf", "NotoSansSymbols2.ttf", "NotoSansCJK.ttc"})
    if (QFontDatabase::addApplicationFont(resourcePrefix +
                                          QLatin1String(file)) < 0)
      qFatal("Cannot load bundled desktop font %s", file);
}

QFont readingFont() {
  auto font = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
#ifdef Q_OS_WIN
  // A stock Windows UI font resolves to 12 logical pixels. Match the
  // 13-pixel Cocoa reading size, keeping larger accessibility settings.
  // Qt already applies the screen's device pixel ratio.
  constexpr int minimumPixels =
      ::neverd::limits::gui_config::kWindowsMinimumReadingPixels;
  if (QFontInfo(font).pixelSize() < minimumPixels) {
    if (font.pixelSize() > 0)
      font.setPixelSize(minimumPixels);
    else {
      const auto dpi = QGuiApplication::primaryScreen()->logicalDotsPerInchY();
      font.setPointSize(qCeil(minimumPixels * 72.0 / dpi));
    }
  }
  font.setStyleName({});
  font.setWeight(std::max(font.weight(), QFont::DemiBold));
#endif
  return font;
}

/// Keep the reading size and any heavier accessibility weight. Windows
/// already uses DemiBold for body text, so it needs Bold for emphasis.
QFont emphasized(QFont font) {
  if (font.weight() < QFont::Bold) {
    font.setStyleName({});
    font.setWeight(font.weight() < QFont::DemiBold ? QFont::DemiBold
                                                   : QFont::Bold);
  }
  return font;
}


QFont withDesktopMetrics(QFont font, const QString &language) {
  // The bundled CJK faces already have regional glyphs. Shaping them
  // again with the desktop's OpenType language can turn an SC comma into
  // a TC comma, even when the chosen family is correct. Do not change
  // QLocale: dates and numbers still belong to the desktop.
  constexpr QFont::Tag localized("locl");
  if (language == "zh-CN" || language == "zh-TW" || language == "ja" ||
      language == "ko")
    font.setFeature(localized, 0);
  else
    font.unsetFeature(localized);

  // Preserve fractional advances for the listing's fixed-column grid.
#ifdef Q_OS_WIN
  font.setHintingPreference(QFont::PreferNoHinting);
#else
  font.setHintingPreference(QFont::PreferVerticalHinting);
#endif
  return font;
}

QStringList configureFallbacks(const QString &language) {
  const auto cjk = language == QLatin1String("ja")      ? "Noto Sans CJK JP"
                   : language == QLatin1String("ko")    ? "Noto Sans CJK KR"
                   : language == QLatin1String("zh-TW") ? "Noto Sans CJK TC"
                                                        : "Noto Sans CJK SC";
  // Punctuation and symbols can inherit the adjacent text's script. Keep
  // their bundled fallbacks on every script, not just Common; otherwise an
  // arrow after Cyrillic or Arabic can pick up a desktop font.
  const QStringList symbols{QStringLiteral("Noto Sans Symbols 2"),
                            QStringLiteral("JetBrains Mono NL"),
                            QLatin1String(cjk)};
  const auto fallback = [&](QChar::Script script, const char *family) {
    QStringList families{QLatin1String(family)};
    families.append(symbols);
    families.removeDuplicates();
    // Qt clears the font cache even when the fallback list is unchanged.
    if (QFontDatabase::applicationFallbackFontFamilies(script) != families)
      QFontDatabase::setApplicationFallbackFontFamilies(script, families);
  };
  fallback(QChar::Script_Han, cjk);
  fallback(QChar::Script_Hiragana, "Noto Sans CJK JP");
  fallback(QChar::Script_Katakana, "Noto Sans CJK JP");
  fallback(QChar::Script_Hangul, "Noto Sans CJK KR");
  fallback(QChar::Script_Arabic, "Noto Sans Arabic");
  fallback(QChar::Script_Cyrillic, "Noto Sans");
  fallback(QChar::Script_Greek, "Noto Sans");
  if (QFontDatabase::applicationFallbackFontFamilies(QChar::Script_Common) !=
      symbols)
    QFontDatabase::setApplicationFallbackFontFamilies(QChar::Script_Common,
                                                      symbols);
  // CoreText shaping can also use the font's own fallback list.
  return {QStringLiteral("Noto Sans"), QLatin1String(cjk),
          QStringLiteral("Noto Sans Arabic"),
          QStringLiteral("Noto Sans Symbols 2"),
          QStringLiteral("JetBrains Mono NL")};
}

} // namespace neverd::gui::fonts
