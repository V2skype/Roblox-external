#pragma once

#include <string>

// Runtime override of the compiled offset table.
//
// The overlay carries the values of exactly one client build (RbxOffsets::kBuild).
// Roblox updates every week or two; a client build that differs from the table can
// still be read through a table dumped from the running client itself. `rbxdump`
// writes that table to `offsets.live.ini`, and this loader applies it in place.

// Contract:
//   * The file is only applied when its `build=` value equals the build id of the
//     client that is actually attached. A foreign table is ignored, not merged.
//   * Every value is parsed and range-checked before anything is written, so a
//     malformed file leaves the compiled table untouched.
//   * Applying a table does not by itself grant writes: the ordinary chain check
//     in Game::Refresh still has to resolve through the new values.
namespace LiveOffsets {

// Applies offsets.live.ini next to this executable, once, if it names `runningBuildId`.
// Safe to call every refresh; only the first call does work.
bool EnsureLoaded(const std::string& runningBuildId);

// Same for an explicit file. `runningBuildId` must be the build the client reports.
// `detail` receives a human-readable outcome for the console and the status panel.
bool LoadFrom(const std::wstring& path, const std::string& runningBuildId, std::string& detail);

// "compiled table" / "offsets.live.ini (version-...)" / the reason the ini was ignored.
const std::string& Status();

// True when an offsets.live.ini for the running build is active.
bool Active();

}  // namespace LiveOffsets
