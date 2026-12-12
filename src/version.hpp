#pragma once

// Product identity, in one place: the updater compares the newest GitHub release tag against
// kVersion, and the panel prints kBuildStamp so a local build can be told apart from a release.
//
// Releasing: bump kVersion, tag the commit `v<kVersion>`, and attach the built
// roblox_external.exe to the GitHub release. The updater looks for that exact asset name.
//
// RBX_BUILD_STAMP is set by CMake at configure time; "dev" means the file was compiled outside
// CMake (an IDE project, a one-off command line), which the panel shows as such.
#ifndef RBX_BUILD_STAMP
#define RBX_BUILD_STAMP "dev"
#endif

namespace BuildInfo {

inline constexpr const char* kVersion = "1.0.0";
inline constexpr const char* kBuildStamp = RBX_BUILD_STAMP;

inline constexpr const char* kOwner = "V2skype";
inline constexpr const char* kRepo = "Roblox-external";
inline constexpr const char* kRepoUrl = "https://github.com/V2skype/Roblox-external";
inline constexpr const char* kReleasesUrl = "https://github.com/V2skype/Roblox-external/releases";
inline constexpr const char* kLatestReleaseApi =
    "https://api.github.com/repos/V2skype/Roblox-external/releases/latest";

// The exe name the updater looks for among a release's assets. It has to match the file you
// upload, not the project name.
inline constexpr const char* kAssetName = "roblox_external.exe";

}  // namespace BuildInfo
