//===- UnrealReleaseTable.inc - Verified official UE/UDK builds -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// Verified official Epic Games Launcher UE4.x/UE5.x and UDK (UE3) release builds.
// Each row is preceded by a public source that states the exact engine version
// and changelist (for example a Build.version manifest or an engine log).
// Unverified changelists are intentionally omitted.
//
// Sorted by (Major, Minor, Patch, Changelist).
//
//===----------------------------------------------------------------------===//

static constexpr OfficialUnrealRelease kOfficialUnrealReleases[] = {
    // Source: https://forums.unrealengine.com/t/very-low-fps-issue-4-5-4-5-1-4-6-preview/295441/4
    {4, 5, 0, 2316912, "++depot+UE4-Releases+4.5", "4.5.0-release", "Epic Games Launcher 4.5.0"},
    // Source: https://forums.unrealengine.com/t/editor-crashed-access-violation-after-pressing-play-or-compile-button/316471
    {4, 7, 6, 2513093, "++depot+UE4-Releases+4.7", "4.7.6-release", "Epic Games Launcher 4.7.6"},
    // Source: https://forums.unrealengine.com/t/4-11-error-build/359241
    {4, 11, 2, 2946394, "++UE4+Release-4.11", "4.11.2-release", "Epic Games Launcher 4.11.2"},
    // Source: https://forums.unrealengine.com/t/open-url-returns-false-after-upgrade/366196/2
    {4, 13, 0, 3072953, "++UE4+Release-4.13", "4.13.0-release", "Epic Games Launcher 4.13.0"},
    // Source: https://forums.unrealengine.com/t/output-log-keeps-generating-steamvr-108-error/374784/2
    {4, 13, 2, 3172292, "++UE4+Release-4.13", "4.13.2-release", "Epic Games Launcher 4.13.2"},
    // Source: https://forums.unrealengine.com/t/how-to-stop-multiple-instances-of-visual-studio/105675
    {4, 18, 3, 3832480, "++UE4+Release-4.18", "4.18.3-release", "Epic Games Launcher 4.18.3"},
    // Source: https://github.com/bowser-js/bowser/issues/263
    {4, 20, 3, 4369336, "++UE4+Release-4.20", "4.20.3-release", "Epic Games Launcher 4.20.3"},
    // Source: https://forums.unrealengine.com/t/442836
    {4, 21, 2, 4753647, "++UE4+Release-4.21", "4.21.2-release", "Epic Games Launcher 4.21.2"},
    // Source: https://thebracket.itch.io/one-knight-in-the-dungeon/devlog/92880/alpha-5-is-live-mostly-quality-of-life-improvements
    {4, 22, 3, 7053642, "++UE4+Release-4.22", "4.22.3-release", "Epic Games Launcher 4.22.3"},
    // Source: https://forums.unrealengine.com/t/the-problem-with-landmass-brush-blueprint/146160
    {4, 24, 3, 11590370, "++UE4+Release-4.24", "4.24.3-release", "Epic Games Launcher 4.24.3"},
    // Source: https://forums.unrealengine.com/t/how-to-get-engine-version-from-uproject-file/72032/3
    {4, 26, 2, 15973114, "++UE4+Release-4.26", "4.26.2-release", "Epic Games Launcher 4.26.2"},
    // Source: https://forums.unrealengine.com/t/help-with-ue4-webviewcontrol-java-error-cannot-find-symbol/1148618/2
    {4, 27, 2, 18319896, "++UE4+Release-4.27", "4.27.2-release", "Epic Games Launcher 4.27.2"},
    // Source: https://egdata.app/builds/6a44256e03689f578630ce9d/install-options
    {5, 0, 0, 19531542, "++UE5+Release-5.0", "5.0.0-release", "Epic Games Launcher 5.0.0"},
    // Source: https://forums.unrealengine.com/t/onfocusreceived-missing-from-bp/606415
    {5, 0, 3, 20979098, "++UE5+Release-5.0", "5.0.3-release", "Epic Games Launcher 5.0.3"},
    // Source: https://forums.unrealengine.com/t/5-1-level-sequence-cannot-play-in-a-world-partition-level/694103
    {5, 1, 0, 23058290, "++UE5+Release-5.1", "5.1.0-release", "Epic Games Launcher 5.1.0"},
    // Source: https://forums.unrealengine.com/t/issues-with-import-heightmaps/1155153
    {5, 1, 1, 23901901, "++UE5+Release-5.1", "5.1.1-release", "Epic Games Launcher 5.1.1"},
    // Source: https://forums.unrealengine.com/t/assertion-failed-computepipelinestate-file-build-ue5-sync-engine-source-runtime-d3d12rhi-private-d3d12statecache-cpp-line-1208/837274/13
    {5, 2, 0, 25360045, "++UE5+Release-5.2", "5.2.0-release", "Epic Games Launcher 5.2.0"},
    // Source: https://forums.unrealengine.com/t/assertion-failed-computepipelinestate-file-build-ue5-sync-engine-source-runtime-d3d12rhi-private-d3d12statecache-cpp-line-1208/837274/13
    {5, 2, 1, 26001984, "++UE5+Release-5.2", "5.2.1-release", "Epic Games Launcher 5.2.1"},
    // Source: https://egdata.app/builds/6a4425a603689f578630ceca
    {5, 3, 0, 27405482, "++UE5+Release-5.3", "5.3.0-release", "Epic Games Launcher 5.3.0"},
    // Source: https://forums.unrealengine.com/t/cannot-build-solution-with-c-20-modules/1336470
    {5, 3, 1, 28051148, "++UE5+Release-5.3", "5.3.1-release", "Epic Games Launcher 5.3.1"},
    // Source: https://forums.unrealengine.com/t/missing-morph-target-curves-in-animation-sequence/1632862
    {5, 3, 2, 29314046, "++UE5+Release-5.3", "5.3.2-release", "Epic Games Launcher 5.3.2"},
    // Source: https://egdata.app/builds/6a4425bb03689f578630ced9/files?view=changes~&page=1
    {5, 4, 0, 33043543, "++UE5+Release-5.4", "5.4.0-release", "Epic Games Launcher 5.4.0"},
    // Source: https://forums.unrealengine.com/t/unable-to-assign-a-world-partition-landscape-to-any-data-layer-in-unreal-engine-5-4-4-all-ui-methods-for-assigning-a-landscape-to-a-data-layer-are-blocked-or-missing/2654271
    {5, 4, 4, 35576357, "++UE5+Release-5.4", "5.4.4-release", "Epic Games Launcher 5.4.4"},
    // Source: https://forums.unrealengine.com/uploads/short-url/3bNwQFvUhAHesmugh0lNrc9U3Hc.log
    {5, 5, 0, 37670630, "++UE5+Release-5.5", "5.5.0-release", "Epic Games Launcher 5.5.0"},
    // Source: https://forums.unrealengine.com/t/visual-studio-code-2022-cant-find-ue5-library/2416197
    {5, 5, 4, 40574608, "++UE5+Release-5.5", "5.5.4-release", "Epic Games Launcher 5.5.4"},
    // Source: https://forums.unrealengine.com/uploads/short-url/hlxbxmo7ZyRdTxVnX0nPglhP9Jb.log
    {5, 6, 0, 43139311, "++UE5+Release-5.6", "5.6.0-release", "Epic Games Launcher 5.6.0"},
    // Source: https://forums.unrealengine.com/uploads/short-url/4zLmq3waclZRT9lPNKCZRxKyTwf.log
    {5, 6, 1, 44394996, "++UE5+Release-5.6", "5.6.1-release", "Epic Games Launcher 5.6.1"},
    // Source: https://github.com/aquanox/SubsystemBrowserPlugin/issues/20
    {5, 7, 0, 47537391, "++UE5+Release-5.7", "5.7.0-release", "Epic Games Launcher 5.7.0"},
    // Source: https://forums.unrealengine.com/t/cant-work-adaptivepathfindingsystem-on-my-unreal-engine-project/2843920
    {5, 7, 4, 51494982, "++UE5+Release-5.7", "5.7.4-release", "Epic Games Launcher 5.7.4"},
    // Source: https://forums.unrealengine.com/t/ue-5-8-bundled-dbghelp-10-0-25291-1000-versus-sdk-10-0-19041-tps-metadata-package-and-notices-clarification/2843927
    {5, 8, 0, 55116800, "++UE5+Release-5.8", "5.8.0-release", "Epic Games Launcher 5.8.0"},
    // Source: https://forums.unrealengine.com/t/ue-5-8-2-github-release-source-vs-launcher-cl-56702186-provenance-clarification/2835062
    {5, 8, 2, 56702186, "++UE5+Release-5.8", "5.8.2-release", "Epic Games Launcher 5.8.2"},
    // Source: https://forums.unrealengine.com/t/ue-5-9-bug-report-editor-deadlocks-on-first-frame-on-macos-when-stage-manager-is-on/2886418
    // Cross-verified: https://forums.unrealengine.com/t/unreal-engine-5-9-0-macos-code-signing-and-gatekeeper-verification-failure/2881896
    {5, 9, 0, 61469031, "++UE5+Release-5.9", "5.9.0-release", "Epic Games Launcher 5.9.0"},
};

// Verified official UDK (Unreal Engine 3) releases.
// Sorted by EngineVersion.
static constexpr OfficialUDKRelease kOfficialUDKReleases[] = {
    // Source: https://en.namu.wiki/w/%EC%96%B8%EB%A6%AC%EC%96%BC%20%EC%97%94%EC%A7%84/UDK
    {8788, 976115, "UDK-2011-08", "UDK 2011-08-BETA"},
    // Source: https://en.namu.wiki/w/%EC%96%B8%EB%A6%AC%EC%96%BC%20%EC%97%94%EC%A7%84/UDK
    {10246, 1340247, "UDK-2012-07", "UDK 2012-07-BETA"},
    // Source: https://en.namu.wiki/w/%EC%96%B8%EB%A6%AC%EC%96%BC%20%EC%97%94%EC%A7%84/UDK
    {10499, 1426632, "UDK-2012-11", "UDK 2012-11-BETA"},
    // Source: https://en.namu.wiki/w/%EC%96%B8%EB%A6%AC%EC%96%BC%20%EC%97%94%EC%A7%84/UDK
    {10897, 1532151, "UDK-2013-02", "UDK 2013-02-BETA"},
    // Source: https://en.namu.wiki/w/%EC%96%B8%EB%A6%AC%EC%96%BC%20%EC%97%94%EC%A7%84/UDK
    {10905, 1667866, "UDK-2013-05", "UDK 2013-05"},
    // Source: https://en.namu.wiki/w/%EC%96%B8%EB%A6%AC%EC%96%BC%20%EC%97%94%EC%A7%84/UDK
    {10907, 1715227, "UDK-2013-07", "UDK 2013-07"},
    // Source: https://forums.unrealengine.com/t/could-someone-work-out-what-verison-of-udk-i-need-to-download-and-where-to-download/20841
    {12097, 1999891, "UDK-2014-02", "UDK 2014-02"},
    // Source: https://en.namu.wiki/w/%EC%96%B8%EB%A6%AC%EC%96%BC%20%EC%97%94%EC%A7%84/UDK
    {12264, 2062495, "UDK-2014-05", "UDK 2014-05"},
    // Source: https://en.namu.wiki/w/%EC%96%B8%EB%A6%AC%EC%96%BC%20%EC%97%94%EC%A7%84/UDK
    {12466, 2243543, "UDK-2014-08", "UDK 2014-08"},
    // Source: https://oldunreal.com/wiki/index.php?title=List_of_Unreal_Engine_games&diff=cur&oldid=22816
    {12791, 2424394, "UDK-2015-02", "UDK 2015-02"},
};
