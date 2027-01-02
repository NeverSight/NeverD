//===- SoftwareUpdateTests.cpp - Update dialog and settings tests ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SoftwareUpdateTests.h"

#include "../Config.h"
#include "Icons.h"
#include "ReviewAppearance.h"
#include "SettingsKeys.h"
#include "SoftwareUpdateDialog.h"
#include "Theme.h"
#include "UpdateSettings.h"

#include "neverd/ReleaseIdentity.h"
#include "neverd/update/Update.h"

#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QIcon>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLayout>
#include <QObject>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <QTextDocument>

using neverd::gui::autoCheckUpdates;
using neverd::gui::defaultAutoCheckUpdates;
using neverd::gui::SoftwareUpdateDialog;
using neverd::gui::updateChannel;

class LocalHttp final : public QObject {
public:
  explicit LocalHttp(QObject *parent = nullptr) : QObject(parent) {
    connect(&server_, &QTcpServer::newConnection, this, [this] {
      while (auto *socket = server_.nextPendingConnection()) {
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
          const auto request = socket->readAll();
          const auto path = request.split(' ').value(1);
          const auto body = routes_.value(path);
          const auto status = body.isNull() ? "404 Not Found" : "200 OK";
          const QByteArray payload =
              body.isNull() ? QByteArray("missing") : body;
          socket->write(
              "HTTP/1.1 " + QByteArray(status) +
              "\r\nContent-Type: application/json\r\nContent-Length: " +
              QByteArray::number(payload.size()) +
              "\r\nConnection: close\r\n\r\n" + payload);
          socket->disconnectFromHost();
        });
      }
    });
  }

  bool listen() { return server_.listen(QHostAddress::LocalHost, 0); }
  quint16 port() const { return server_.serverPort(); }
  void route(const QByteArray &path, const QByteArray &body) {
    routes_.insert(path, body);
  }

private:
  QTcpServer server_;
  QHash<QByteArray, QByteArray> routes_;
};

void SoftwareUpdateTests::initTestCase() {
  // Set up the default QSettings constructor before Theme reads it. The
  // Windows registry backend cannot write an unnamed organization.
  QVERIFY(settings_.isValid());
  QCoreApplication::setOrganizationName("NeverDTests");
  QCoreApplication::setApplicationName("SoftwareUpdateTests");
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                     settings_.path());
  QVERIFY(QSettings().isWritable());

  // Register the bundled fonts before measuring any dialog, as the workbench
  // does. Otherwise the copy icon's first paint can change the font resolved
  // for Sans Serif after the button has cached its size hint on Linux.
  neverd::gui::Theme::instance();
}

void SoftwareUpdateTests::init() {
  QSettings settings;
  settings.remove(QLatin1String(neverd::gui::settings::AutoCheckUpdates));
  settings.remove(QLatin1String(neverd::gui::settings::UpdateChannel));
  settings.remove(QLatin1String(neverd::gui::settings::SkippedUpdateTag));
}

void SoftwareUpdateTests::developmentBuildsDoNotAutoCheckByDefault() {
  QCOMPARE(QLatin1String(neverd::ReleaseChannel), QLatin1String("dev"));
  QVERIFY(!defaultAutoCheckUpdates());
  QVERIFY(!autoCheckUpdates());
}

void SoftwareUpdateTests::channelDefaultsToNightlyOnDevelopmentBuilds() {
  QCOMPARE(QLatin1String(neverd::ReleaseChannel), QLatin1String("dev"));
  QCOMPARE(updateChannel(), neverd::update::Channel::Nightly);
  QSettings().setValue(QLatin1String(neverd::gui::settings::UpdateChannel),
                       QStringLiteral("nightly"));
  QCOMPARE(updateChannel(), neverd::update::Channel::Nightly);
  QSettings().setValue(QLatin1String(neverd::gui::settings::UpdateChannel),
                       QStringLiteral("stable"));
  QCOMPARE(updateChannel(), neverd::update::Channel::Stable);
}

void SoftwareUpdateTests::checkingAndCurrentDoNotShowAnEmptyNotesPane() {
  LocalHttp http;
  QVERIFY(http.listen());
  http.route("/manifest", R"({"tag":"v1.0.0","release_id":"1.0.0",
      "commit":"old","notes":"No longer relevant","assets":[]})");
  qputenv("NEVERD_UPDATE_MANIFEST_URL", QByteArray("http://127.0.0.1:") +
                                            QByteArray::number(http.port()) +
                                            "/manifest");
  SoftwareUpdateDialog dialog(nullptr, nullptr,
                              neverd::update::InstallMode::Unknown);
  QSignalSpy current(&dialog, &SoftwareUpdateDialog::upToDate);
  auto *notes = dialog.findChild<QTextBrowser *>("updateNotes");
  auto *later = dialog.findChild<QPushButton *>("updateLater");
  QVERIFY(notes && later);
  dialog.startCheck(true);
  dialog.show();
  QVERIFY(!notes->isVisible());
  const int checkingHeight = dialog.height();
  QTRY_COMPARE(current.size(), 1);
  QVERIFY(!notes->isVisible());
  QVERIFY(later->isVisible());
  QCOMPARE(later->text(), dialog.tr("Close"));
  QCOMPARE(dialog.height(), checkingHeight);
  QVERIFY(dialog.height() < dialog.fontMetrics().height() * 14);

  // A white checkbox tick disappears on the light title bar.
  using neverd::gui::Theme;
  auto &theme = Theme::instance();
  const auto restore = qScopeGuard(
      [&theme, previous = theme.choice()] { theme.setChoice(previous); });
  const auto mark = [&dialog] {
    const int side = dialog.style()->pixelMetric(QStyle::PM_SmallIconSize);
    return dialog.windowIcon().pixmap(side).toImage();
  };
  theme.setChoice(Theme::Choice::HighContrastDark);
  const auto dark = mark();
  QVERIFY(!dark.isNull());
  theme.setChoice(Theme::Choice::HighContrastLight);
  QVERIFY(!mark().isNull());
  QVERIFY(mark() != dark);
}

void SoftwareUpdateTests::failedCheckKeepsTheShortReasonBesideTheVersion() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin =
      QByteArray("http://127.0.0.1:") + QByteArray::number(http.port());
  qputenv("NEVERD_UPDATE_MANIFEST_URL", origin + "/manifest");
  qputenv("NEVERD_UPDATE_RELEASES_API_URL", origin + "/releases");
  SoftwareUpdateDialog dialog(nullptr, nullptr,
                              neverd::update::InstallMode::Unknown);
  auto *status = dialog.findChild<QLabel *>("updateStatus");
  auto *current = dialog.findChild<QLabel *>("updateVersions");
  auto *retry = dialog.findChild<QPushButton *>("updateRetry");
  QVERIFY(status && current && retry);
  // After showing long release notes, the window can be taller than
  // the retry view. Extra space should not split the two lines.
  dialog.resize(490, 428);
  dialog.startCheck(true);
  dialog.show();
  QTRY_VERIFY(retry->isVisible());
  QCOMPARE(status->text(),
           dialog.tr("Could not check for updates: %1").arg("HTTP 404"));
  QTRY_VERIFY(current->y() - status->y() < dialog.fontMetrics().height() * 3);
  QVERIFY(retry->geometry().bottom() > dialog.height() - 3 * retry->height());
}

void SoftwareUpdateTests::dialogShowsNewerReleaseFromLocalManifest() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  const QByteArray manifest = R"({
      "schema": 1,
      "channel": "stable",
      "tag": "v3389.0.2",
      "release_id": "3389.0.2",
      "commit": "abcdef1234567890",
      "notes": "Local fixture notes",
      "html_url": "https://example.test/release",
      "assets": [{
        "name": "NeverD.pkg",
        "url": "http://127.0.0.1/NeverD.pkg",
        "size": 2048,
        "sha256": "00",
        "install_modes": ["MacOSSignedPkg"]
      }]
    })";
  http.route("/update-manifest.json", manifest);
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/update-manifest.json")).toUtf8());
  qputenv("NEVERD_UPDATE_RELEASES_API_URL",
          (origin + QStringLiteral("/releases")).toUtf8());

  SoftwareUpdateDialog dialog;
  dialog.startCheck(true);
  dialog.show();
  QTRY_VERIFY(dialog.findChild<QLabel *>("updateVersions")
                  ->text()
                  .contains(QStringLiteral("3389.0.2")));
  QCOMPARE(dialog.findChild<QLabel *>("updateStatus")->text(),
           dialog.tr("A newer NeverD is available."));
  auto *notes = dialog.findChild<QTextBrowser *>("updateNotes");
  QVERIFY(notes && notes->isVisible());
  QCOMPARE(notes->toPlainText(), QStringLiteral("Local fixture notes"));
  auto *skip = dialog.findChild<QPushButton *>("updateSkip");
  auto *primary = dialog.findChild<QPushButton *>("updatePrimary");
  QVERIFY(primary->isVisible() && primary->property("mainAction").toBool());
  QVERIFY(!skip->isDefault() && !skip->autoDefault());
  // Reading a release must never make Return skip or install it.
  notes->setFocus();
  QTest::keyClick(notes, Qt::Key_Return);
  QVERIFY(dialog.isVisible());
  dialog.reject();
}

void SoftwareUpdateTests::dialogFallsBackToReleasesApi() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  http.route("/releases", R"([
      {"tag_name":"v3389.0.3","draft":false,"body":"From API",
       "html_url":"https://example.test/api","assets":[]}
    ])");
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/missing.json")).toUtf8());
  qputenv("NEVERD_UPDATE_RELEASES_API_URL",
          (origin + QStringLiteral("/releases")).toUtf8());

  SoftwareUpdateDialog dialog;
  dialog.startCheck(true);
  QTRY_VERIFY(dialog.findChild<QLabel *>("updateVersions")
                  ->text()
                  .contains(QStringLiteral("3389.0.3")));
}

void SoftwareUpdateTests::skipPersistsTheOfferedTag() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  http.route("/update-manifest.json", R"({
      "tag":"v3389.0.4","release_id":"3389.0.4","commit":"c",
      "notes":"skip","html_url":"https://example.test","assets":[]
    })");
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/update-manifest.json")).toUtf8());

  SoftwareUpdateDialog dialog;
  dialog.startCheck(true);
  dialog.show();
  QTRY_VERIFY(dialog.findChild<QPushButton *>("updateSkip")->isVisible());
  dialog.findChild<QPushButton *>("updateSkip")->click();
  QCOMPARE(QSettings()
               .value(QLatin1String(neverd::gui::settings::SkippedUpdateTag))
               .toString(),
           QStringLiteral("v3389.0.4"));
}

void SoftwareUpdateTests::downloadDirectoryUsesTheUserUpdateCache() {
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  qputenv("NEVERD_UPDATE_CACHE_DIR", cache.path().toUtf8());
  QCOMPARE(
      QString::fromStdString(neverd::update::defaultUpdateCacheDirectory()),
      cache.path());
}

void SoftwareUpdateTests::systemPackageDialogOffersOpenAndCopy() {
  using neverd::gui::Theme;
  auto &theme = Theme::instance();
  const auto restore = qScopeGuard(
      [&theme, previous = theme.choice()] { theme.setChoice(previous); });
  theme.apply();
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  const QByteArray package = "deb-bytes";
  const auto digest =
      QCryptographicHash::hash(package, QCryptographicHash::Sha256).toHex();
  http.route("/update-manifest.json",
             QJsonDocument(
                 QJsonObject{{"tag", "v3389.0.5"},
                             {"release_id", "3389.0.5"},
                             {"commit", "d"},
                             {"notes", "deb"},
                             {"html_url", "https://example.test"},
                             {"assets",
                              QJsonArray{QJsonObject{
                                  {"name", "neverd.deb"},
                                  {"url", origin + "/neverd.deb"},
                                  {"size", 9},
                                  {"sha256", QString::fromLatin1(digest)},
                                  {"install_modes", QJsonArray{"LinuxDeb"}}}}}})
                 .toJson());
  http.route("/neverd.deb", package);
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/update-manifest.json")).toUtf8());
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  qputenv("NEVERD_UPDATE_CACHE_DIR", cache.path().toUtf8());

  SoftwareUpdateDialog dialog(nullptr, nullptr,
                              neverd::update::InstallMode::LinuxDeb);
  dialog.startCheck(true);
  dialog.show();
  QTRY_VERIFY(dialog.findChild<QPushButton *>("updatePrimary")->isVisible());
  QCOMPARE(dialog.findChild<QPushButton *>("updatePrimary")->text(),
           dialog.tr("Download"));
  dialog.findChild<QPushButton *>("updatePrimary")->click();
  QTRY_COMPARE(dialog.findChild<QPushButton *>("updatePrimary")->text(),
               dialog.tr("Open Package"));
  auto *copy = dialog.findChild<QPushButton *>("updateCopyCommand");
  QVERIFY(copy->isVisible());
  auto *later = dialog.findChild<QPushButton *>("updateLater");
  auto *primary = dialog.findChild<QPushButton *>("updatePrimary");
  auto *skip = dialog.findChild<QPushButton *>("updateSkip");
  // Simulate a long translation in a narrow dialog. The last two
  // controls stay together and the secondary actions can wrap.
  skip->setText(QString(28, QLatin1Char('M')));
  primary->setText(QString(19, QLatin1Char('M')));
  dialog.resize(448, 200);
  QCoreApplication::processEvents();
  for (auto *button : {skip, later, copy, primary}) {
    QVERIFY(dialog.rect().contains(button->geometry()));
    QVERIFY(button->width() >= button->minimumSizeHint().width());
  }
  QCOMPARE(primary->geometry().center().y(), later->geometry().center().y());
  QVERIFY(!copy->geometry().intersects(later->geometry()));
  auto *notes = dialog.findChild<QTextBrowser *>("updateNotes");
  auto *status = dialog.findChild<QLabel *>("updateStatus");
  QVERIFY(!notes->geometry().intersects(status->geometry()));
  // Once it contains the package path this is body text, not a heading.
  // Changing themes must not re-bold it and move the actions down a line.
  QCOMPARE(status->font().weight(), dialog.font().weight());
  const QRect before = copy->geometry();
  const QRect adjacent = later->geometry();
  const auto minimum = copy->minimumSize();
  const auto maximum = copy->maximumSize();
  const auto glyph = [copy](const QIcon &icon) {
    return icon.pixmap(copy->iconSize(), copy->devicePixelRatioF()).toImage();
  };
  const auto idle = copy->icon();
  const auto check = neverd::gui::icon(QStringLiteral("copied"));
  copy->click();
  QCoreApplication::processEvents();
  QCOMPARE(copy->text(), dialog.tr("Copied"));
  QCOMPARE(glyph(copy->icon()), glyph(check));
  QVERIFY(glyph(copy->icon()) != glyph(idle));
  QCOMPARE(copy->geometry(), before);
  QCOMPARE(later->geometry(), adjacent);
  QVERIFY(QApplication::clipboard()->text().contains(
      QStringLiteral("sudo apt install")));
  QVERIFY(dialog.findChild<QLabel *>("updateStatus")
              ->text()
              .contains(QStringLiteral("neverd.deb")));

  // Exercise a taller size hint during feedback even on platforms where
  // both captions happen to have the same font metrics.
  copy->click();
  const auto first = glyph(copy->icon());
  theme.setMode(theme.dark() ? Theme::Mode::Light : Theme::Mode::Dark);
  QCOMPARE(glyph(copy->icon()), glyph(check));
  QVERIFY(glyph(copy->icon()) != first);
  const auto iconSize = copy->iconSize();
  copy->setIconSize(QSize(iconSize.width(), before.height() + 1));
  QCoreApplication::processEvents();
  QCOMPARE(status->font().weight(), dialog.font().weight());
  QCOMPARE(copy->geometry(), before);
  QCOMPARE(later->geometry(), adjacent);
  copy->setIconSize(iconSize);
  QTRY_COMPARE(copy->text(), dialog.tr("Copy Install Command"));
  QCOMPARE(glyph(copy->icon()), glyph(idle));
  QCOMPARE(copy->minimumSize(), minimum);
  QCOMPARE(copy->maximumSize(), maximum);
  QTRY_COMPARE(copy->geometry(), before);

  // Styles can give the primary and ordinary buttons opposite height parity.
  const int even = (qMax(primary->height(), later->height()) + 1) & ~1;
  later->setMinimumHeight(even);
  primary->setMinimumHeight(even + 1);
  QCoreApplication::processEvents();
  QCOMPARE(primary->geometry().center().y(), later->geometry().center().y());
}

void SoftwareUpdateTests::portableDialogDownloadsTheMatchingArchive() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  const QByteArray package = "portable-bytes";
  const auto digest =
      QCryptographicHash::hash(package, QCryptographicHash::Sha256).toHex();
  http.route("/update-manifest.json",
             QJsonDocument(
                 QJsonObject{
                     {"tag", "v3389.0.6"},
                     {"release_id", "3389.0.6"},
                     {"commit", "e"},
                     {"notes", "portable"},
                     {"html_url", "https://example.test"},
                     {"assets",
                      QJsonArray{QJsonObject{
                          {"name", "neverd-linux.tar.xz"},
                          {"url", origin + "/portable.tar.xz"},
                          {"size", 14},
                          {"sha256", QString::fromLatin1(digest)},
                          {"install_modes", QJsonArray{"LinuxPortableTar"}}}}}})
                 .toJson());
  http.route("/portable.tar.xz", package);
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/update-manifest.json")).toUtf8());
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  qputenv("NEVERD_UPDATE_CACHE_DIR", cache.path().toUtf8());

  SoftwareUpdateDialog dialog(nullptr, nullptr,
                              neverd::update::InstallMode::LinuxPortableTar);
  dialog.startCheck(true);
  dialog.show();
  QTRY_VERIFY(dialog.findChild<QPushButton *>("updatePrimary")->isVisible());
  QCOMPARE(dialog.findChild<QPushButton *>("updatePrimary")->text(),
           dialog.tr("Download"));
  dialog.findChild<QPushButton *>("updatePrimary")->click();
  auto *progress = dialog.findChild<QProgressBar *>("updateProgress");
  QVERIFY(progress && progress->isVisible());
  QCOMPARE(progress->maximum(), 0);
  // Reopening while the download is pending must not start a check
  // over the transfer or leave a stale progress indication.
  dialog.startCheck(true);
  QVERIFY(progress->isVisible());
  QTRY_COMPARE(dialog.findChild<QPushButton *>("updatePrimary")->text(),
               dialog.tr("Install && Restart"));
  QVERIFY(!progress->isVisible());
  QVERIFY(QFile::exists(cache.path() + QStringLiteral("/neverd-linux.tar.xz")));
}

void SoftwareUpdateTests::releaseNotesFitWrappedText_data() {
  using Choice = neverd::gui::Theme::Choice;
  QTest::addColumn<int>("choice");
  QTest::addColumn<bool>("longNotes");
  for (auto choice : {Choice::System, Choice::Dark, Choice::Light,
                      Choice::HighContrastDark, Choice::HighContrastLight}) {
    const auto name = neverd::gui::Theme::choiceName(choice);
    for (bool longNotes : {false, true})
      QTest::addRow("%s-%s", qPrintable(name), longNotes ? "long" : "wrapped")
          << int(choice) << longNotes;
  }
}

void SoftwareUpdateTests::releaseNotesFitWrappedText() {
  using neverd::gui::Theme;
  QFETCH(int, choice);
  QFETCH(bool, longNotes);
  neverd::gui::test::ReviewLanguage language;
  QVERIFY(language.install());
  auto &theme = Theme::instance();
  const auto restore = qScopeGuard(
      [&theme, previous = theme.choice()] { theme.setChoice(previous); });
  theme.setChoice(Theme::Choice(choice));
  theme.apply();

  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin =
      QByteArray("http://127.0.0.1:") + QByteArray::number(http.port());
  qputenv("NEVERD_UPDATE_MANIFEST_URL", origin + "/manifest");
  qputenv("NEVERD_UPDATE_RELEASES_API_URL", origin + "/releases");
  const auto paragraph = QStringLiteral(
      "This release improves navigation in the workbench. Search results "
      "keep your selection when you switch views, and long function names "
      "are easier to distinguish in narrow panes. Keyboard focus stays on "
      "the active pane after you close a preview. ");
  const auto text = paragraph.repeated(longNotes ? 30 : 1).trimmed();
  http.route("/manifest",
             QJsonDocument(QJsonObject{{"tag", "v3389.0.7"},
                                       {"release_id", "3389.0.7"},
                                       {"commit", "abcdef1234567890"},
                                       {"notes", text},
                                       {"assets", QJsonArray{}}})
                 .toJson());
  SoftwareUpdateDialog dialog(nullptr, nullptr,
                              neverd::update::InstallMode::Unknown);
  auto *notes = dialog.findChild<QTextBrowser *>("updateNotes");
  auto *primary = dialog.findChild<QPushButton *>("updatePrimary");
  QVERIFY(notes && primary);
  const auto captures = qEnvironmentVariable("NEVERD_APPEARANCE_CAPTURES");
  const auto prefix = captures + "/update-" + QTest::currentDataTag();
  dialog.startCheck(true);
  dialog.show();
  if (!captures.isEmpty() && !longNotes) {
    QVERIFY(QDir().mkpath(captures));
    QVERIFY(dialog.grab().save(prefix + "-checking.png"));
  }
  QTRY_VERIFY(notes->isVisible() && primary->isVisible());
  QCoreApplication::processEvents();
  if (!captures.isEmpty()) {
    QVERIFY(QDir().mkpath(captures));
    QVERIFY(dialog.grab().save(prefix + ".png"));
  }
  QCOMPARE(notes->toPlainText(), text);
  // A short paragraph should fit without scrolling. Longer releases stay
  // scrollable rather than pushing the actions out of the window.
  QCOMPARE(notes->verticalScrollBar()->maximum() > 0, longNotes);
  if (!longNotes) {
    // A hidden browser may initially wrap at a much smaller width. Do not
    // leave a six-line gap after the three-line paragraph when it opens.
    QVERIFY(notes->viewport()->height() - notes->document()->size().height() <=
            notes->fontMetrics().lineSpacing());
  }
  QVERIFY(dialog.rect().contains(primary->geometry()));
  QVERIFY(notes->geometry().bottom() < primary->geometry().top());

  // Align the visible edge: text in normal themes, outline in high contrast.
  auto *skip = dialog.findChild<QPushButton *>("updateSkip");
  QVERIFY(skip && skip->isVisible());
  auto *versions = dialog.findChild<QLabel *>("updateVersions");
  auto *detail = dialog.findChild<QLabel *>("updateDetail");
  QVERIFY(versions && detail);
  const auto original = dialog.layoutDirection();
  dialog.resize(qMax(dialog.width(), dialog.sizeHint().width()),
                dialog.height());
  for (auto direction : {Qt::LeftToRight, Qt::RightToLeft}) {
    dialog.setLayoutDirection(direction);
    dialog.layout()->activate();
    QCOMPARE(versions->geometry().center().y(),
             detail->geometry().center().y());
    QVERIFY(!versions->geometry().intersects(detail->geometry()));
    QCOMPARE(versions->alignment().testFlag(Qt::AlignRight),
             direction == Qt::RightToLeft);
    QStyleOptionButton option;
    option.initFrom(skip);
    const auto contents =
        skip->style()
            ->subElementRect(QStyle::SE_PushButtonContents, &option, skip)
            .translated(skip->pos());
    const auto edge = theme.highContrast() ? skip->geometry() : contents;
    if (dialog.isRightToLeft())
      QCOMPARE(edge.right(), notes->geometry().right());
    else
      QCOMPARE(edge.left(), notes->x());
    QVERIFY(dialog.rect().contains(skip->geometry()));
  }
  // A narrow window gives the metadata its own row before squeezing the
  // version pair. Keep the notes and the actions below the wrapped lines.
  dialog.setLayoutDirection(original);
  dialog.resize(340, dialog.height());
  QCoreApplication::processEvents();
  QVERIFY(!versions->geometry().intersects(detail->geometry()));
  const int natural =
      detail->fontMetrics().size(Qt::TextSingleLine, detail->text()).width();
  if (versions->width() + natural > notes->width())
    QVERIFY(versions->geometry().bottom() < detail->y());
  QVERIFY(detail->height() >= detail->heightForWidth(detail->width()));
  QVERIFY(detail->geometry().bottom() < notes->y());
  QVERIFY(notes->geometry().bottom() < primary->y());
  if (!captures.isEmpty() && !longNotes)
    QVERIFY(dialog.grab().save(prefix + "-narrow.png"));
}

QTEST_MAIN(SoftwareUpdateTests)
