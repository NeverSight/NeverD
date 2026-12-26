#pragma once

#include <QObject>

class SoftwareUpdateTests : public QObject {
  Q_OBJECT
private slots:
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
