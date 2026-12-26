//===- HarnessAppearance.h - Standalone appearance settings -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Per-directory preferences for the standalone Harness. Inherited choices
/// are resolved again when the window becomes active.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_PLATFORM_HARNESSAPPEARANCE_H
#define NEVERD_TOOLS_HARNESS_PLATFORM_HARNESSAPPEARANCE_H

#include <QColor>
#include <QFont>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

namespace neverd::harness {

class HarnessAppearance final : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString language READ language NOTIFY languageChanged)
  Q_PROPERTY(bool rightToLeft READ rightToLeft NOTIFY languageChanged)
  Q_PROPERTY(int themeMode READ themeMode NOTIFY themeChanged)
  Q_PROPERTY(bool light READ light NOTIFY themeChanged)
  Q_PROPERTY(bool highContrast READ highContrast NOTIFY themeChanged)
  Q_PROPERTY(QVariantList languages READ languages CONSTANT)
  Q_PROPERTY(QVariantList sizes READ sizes CONSTANT)
  Q_PROPERTY(QVariantMap defaults READ defaults CONSTANT)
  Q_PROPERTY(QVariantMap preferences READ preferences NOTIFY preferencesChanged)
  Q_PROPERTY(QFont interfaceFont READ interfaceFont NOTIFY fontsChanged)
  Q_PROPERTY(
      qreal conversationPoints READ conversationPoints NOTIFY fontsChanged)
  Q_PROPERTY(qreal codePoints READ codePoints NOTIFY fontsChanged)

public:
  /// The columns of the workbench's color tables.
  enum Mode { Dark, Light, HighContrastDark, HighContrastLight };
  Q_ENUM(Mode)

  HarnessAppearance(const QString &directory, const QFont &desktopFont,
                    QObject *parent = nullptr);
  Q_INVOKABLE void refresh();
  /// Adjust this window's reading fonts in logical pixels; zero resets both.
  Q_INVOKABLE int adjustReadingSize(int step);
  /// Return an empty string on success. Failed writes leave the window alone.
  Q_INVOKABLE QString save(const QVariantMap &values);
  QVariantList languages() const;
  QVariantList sizes() const;
  QVariantMap defaults() const;
  QVariantMap preferences() const { return Preferences; }
  QFont interfaceFont() const { return InterfaceFont; }
  qreal conversationPoints() const;
  qreal codePoints() const;

  QString language() const { return Language; }
  bool rightToLeft() const;
  int themeMode() const { return Shown; }
  bool light() const { return Shown == Light || Shown == HighContrastLight; }
  bool highContrast() const {
    return Shown == HighContrastDark || Shown == HighContrastLight;
  }
  /// Resolve the sample palette without applying a scheme or writing
  /// preferences.
  Q_INVOKABLE QVariantMap previewTheme(const QString &choice) const;
  /// A workbench chrome role (ChromeColors.def) in the shown theme.
  Q_INVOKABLE QColor chromeColor(const QString &name, int mode) const;
  /// A workbench code-view role (ThemeColors.def) in the shown theme.
  Q_INVOKABLE QColor themeColor(const QString &name, int mode) const;

  /// Keep the typed part of a long picker label visible without rich text.
  Q_INVOKABLE QString filterExcerpt(const QString &text,
                                    const QStringList &words, const QFont &font,
                                    qreal width) const;

signals:
  void languageChanged();
  void themeChanged();
  void preferencesChanged();
  void readingSizeAboutToChange();
  void fontsChanged();

private:
  Mode resolveTheme(const QString &choice) const;
  void showTheme();
  void updateFonts();
  qreal defaultConversationPoints() const;
  qreal defaultCodePoints() const;
  qreal points(const QString &key, qreal automatic) const;
  qreal readingPoints(qreal base) const;
  const QString Path;
  const QFont DesktopFont;
  const qreal PointsPerPixel;
  int ReadingOffset = 0;
  QVariantMap Preferences;
  QFont InterfaceFont;
  QString Language;
  QString Choice;
  Mode Shown = Dark;
};

} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_PLATFORM_HARNESSAPPEARANCE_H
