#include "Language.h"

#include "Theme.h"

#include <QApplication>
#include <QCoreApplication>
#include <QLibraryInfo>
#include <QLocale>
#include <QRegularExpression>
#include <QSettings>
#include <QTranslator>

namespace neverd::gui {
namespace {
constexpr char LanguageKey[] = "ui/language";
constexpr char DefaultLanguage[] = "en";

struct LanguageEntry {
  const char *code;
  const char *selfName;
};
constexpr LanguageEntry LanguageTable[] = {
#define NEVERD_LANGUAGE(Code, SelfName) {Code, SelfName},
#include "Languages.def"
};

// Some qtbase catalogs still have only the labels without access keys.
// Keep the new keys in lupdate input; Qt's own translation wins when present.
[[maybe_unused]] constexpr const char *FileDialogLabels[] = {
    QT_TRANSLATE_NOOP("QFileDialog", "&Look in:"),
    QT_TRANSLATE_NOOP("QFileDialog", "Files of &type:")};

QTranslator &applicationTranslator() {
  static QTranslator translator;
  return translator;
}
QTranslator &qtTranslator() {
  static QTranslator translator;
  return translator;
}
} // namespace

QString withoutMnemonic(QString text) {
  if (!text.contains(u'&'))
    return text;
  // In several translations the access key is a suffix, before or after
  // the ellipsis. Hiding just the ampersand would leave a stray "(F)".
  static const QRegularExpression appended(
      QStringLiteral("\\s*[(\\x{FF08}]&[^&][)\\x{FF09}](?=(?:…|\\.{3})?$)"));
  text.remove(appended);
  for (qsizetype i = 0; i < text.size(); ++i)
    if (text.at(i) == u'&')
      text.remove(i, 1);
  return text;
}

QString commandTitle(const QString &action) {
  QString name = withoutMnemonic(action);
  if (name.endsWith(QStringLiteral("...")))
    name.chop(3);
  else if (name.endsWith(u'…'))
    name.chop(1);
  return name.trimmed();
}

const QVector<Language> &languages() {
  static const QVector<Language> list = [] {
    QVector<Language> result;
    for (const auto &entry : LanguageTable)
      result.append(
          {QString::fromLatin1(entry.code), QString::fromUtf8(entry.selfName)});
    return result;
  }();
  return list;
}

QString currentLanguage() {
  const QString saved = QSettings().value(LanguageKey).toString();
  for (const auto &language : languages())
    if (language.code == saved)
      return saved;
  // First start is English until the user picks a language.
  return QString::fromLatin1(DefaultLanguage);
}

void applyLanguage(const QString &code) {
  bool known = false;
  for (const auto &language : languages())
    known = known || language.code == code;
  if (!known)
    return;
  QCoreApplication::removeTranslator(&applicationTranslator());
  QCoreApplication::removeTranslator(&qtTranslator());
  QString resource = code;
  resource.replace(QLatin1Char('-'), QLatin1Char('_'));
  if (code != QLatin1String(DefaultLanguage)) {
    if (applicationTranslator().load(QStringLiteral(":/i18n/neverd_") +
                                     resource + QStringLiteral(".qm")))
      QCoreApplication::installTranslator(&applicationTranslator());
    if (qtTranslator().load(QLocale(resource), QStringLiteral("qtbase"),
                            QStringLiteral("_"),
                            QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
      QCoreApplication::installTranslator(&qtTranslator());
  }
  if (qobject_cast<QApplication *>(QCoreApplication::instance()))
    QApplication::setLayoutDirection(QLocale(resource).textDirection());
  QSettings().setValue(LanguageKey, code);
  if (qobject_cast<QApplication *>(QCoreApplication::instance()))
    Theme::instance().apply();
}

} // namespace neverd::gui
