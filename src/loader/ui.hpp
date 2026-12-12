#pragma once

// The loader window's contents. main.cpp owns the window and the D3D device; this file only draws.

#include "core.hpp"

#include <string>

namespace LoaderUi {

struct State {
    Loader::Mode mode = Loader::Mode::Usermode;
    Loader::Driver::ProbeResult probe;
    bool probeAttempted = false;

    std::wstring overlayPath;
    bool overlayPresent = false;
    DWORD runningPid = 0;

    std::wstring status;
    bool statusBad = false;
    bool launched = false;

    // Seconds between automatic driver re-probes once kernel mode has been looked at, so someone
    // who loads the driver while the loader sits open does not have to click Re-check.
    double nextProbe = 0.0;
};

// Fills path/placement facts and probes the driver once.
void Init(State& state);

// Applies the loader's ImGui theme. Called once after ImGui::CreateContext.
void ApplyTheme();

// Draws the window contents. Returns true when the loader should close.
bool Draw(State& state);

}  // namespace LoaderUi
