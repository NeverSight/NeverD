#pragma once

#include <QObject>
#include <QTemporaryDir>

class SoftwareUpdateTests : public QObject {
  Q_OBJECT
  QTemporaryDir settings_;

private slots:
  void initTestCase();
  void init();
  void developmentBuildsDoNotAutoCheckByDefault();
  void channelDefaultsToNightlyOnDevelopmentBuilds();
  void checkingAndCurrentDoNotShowAnEmptyNotesPane();
  void failedCheckKeepsTheShortReasonBesideTheVersion();
  void dialogShowsNewerReleaseFromLocalManifest();
  void dialogFallsBackToReleasesApi();
  void skipPersistsTheOfferedTag();
  void downloadDirectoryUsesTheUserUpdateCache();
  void systemPackageDialogOffersOpenAndCopy();
  void portableDialogDownloadsTheMatchingArchive();
};
