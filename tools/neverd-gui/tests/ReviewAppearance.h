//===- ReviewAppearance.h - Workbench themes and translations -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the shipped themes and translations without changing user settings.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_GUI_TESTS_REVIEWAPPEARANCE_H
#define NEVERD_TOOLS_GUI_TESTS_REVIEWAPPEARANCE_H

#include "Theme.h"

#include <QGuiApplication>
#include <QLibraryInfo>
#include <QLocale>
#include <QScopeGuard>
#include <QString>
#include <QTest>
#include <QTranslator>

namespace neverd::gui::test {

inline void addThemeChoices() {
  QTest::addColumn<int>("choice");
  for (auto choice : {Theme::Choice::Dark, Theme::Choice::Light,
                      Theme::Choice::HighContrastDark,
                      Theme::Choice::HighContrastLight, Theme::Choice::System})
    QTest::newRow(qPrintable(Theme::choiceName(choice))) << int(choice);
}

inline auto applyReviewTheme() {
  QFETCH(int, choice);
  auto &theme = Theme::instance();
  const auto old = theme.choice();
  theme.setChoice(Theme::Choice(choice));
  theme.apply();
  return qScopeGuard([old] { Theme::instance().setChoice(old); });
}

class ReviewLanguage {
public:
  bool install() {
    const auto path = qEnvironmentVariable("NEVERD_REVIEW_TRANSLATION");
    if (path.isEmpty())
      return true;
    if (!workbench_.load(path) ||
        !QCoreApplication::installTranslator(&workbench_))
      return false;
    // Use localized standard buttons where the desktop supplies them.
    const QLocale locale(workbench_.language());
    if (qt_.load(locale, QStringLiteral("qtbase"), QStringLiteral("_"),
                 QLibraryInfo::path(QLibraryInfo::TranslationsPath)) &&
        !QCoreApplication::installTranslator(&qt_))
      return false;
    QGuiApplication::setLayoutDirection(locale.textDirection());
    return true;
  }

  ~ReviewLanguage() {
    if (!workbench_.isEmpty())
      QGuiApplication::setLayoutDirection(previous_);
  }

private:
  const Qt::LayoutDirection previous_ = QGuiApplication::layoutDirection();
  QTranslator workbench_;
  QTranslator qt_;
};

} // namespace neverd::gui::test

#endif // NEVERD_TOOLS_GUI_TESTS_REVIEWAPPEARANCE_H
