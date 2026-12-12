#pragma once

// Launcher core. Everything here runs before the overlay exists, so nothing in this file touches
// the game: resolve the overlay next to this exe, refuse a second instance, optionally probe the
// kernel driver, then spawn the overlay with the mode it was started in.

#include <windows.h>

#include <cstdint>
#include <string>

#include "kernel_proto.hpp"

namespace Loader {

enum class Mode {
    Usermode = 0,
    Kernel = 1,
};

struct SpawnResult {
    bool ok = false;
    DWORD pid = 0;
    DWORD error = 0;
    std::wstring message;
};

// Full path of the overlay (roblox_external.exe) in this executable's directory. Empty when the
// file is not there, which the caller must show instead of silently launching nothing.
std::wstring OverlayPath();

// Same-directory file, for the missing-file message.
std::wstring Directory();

// pid of a running roblox_external.exe, 0 when none. Compared by file name only, so a copy in
// another folder does not block this one.
DWORD RunningOverlayPid();

// Starts the overlay with `--mode <usermode|kernel>` and returns immediately. `dir` is the
// loader's own directory so the overlay's ini, offsets table and crash log stay together.
SpawnResult SpawnOverlay(Mode mode);

// ---------------------------------------------------------------------------------------------
// Kernel driver probe.
//
// The overlay's default memory traffic is handle based (OpenProcess + ReadProcessMemory). Kernel
// mode replaces that with IOCTLs to \\.\Illuminati, whose contract lives in kernel_proto.hpp.
// The .sys is not part of this repository: on a machine without it Probe() reports present = false
// and the loader disables the kernel option instead of launching a mode that cannot work.
// ---------------------------------------------------------------------------------------------
namespace Driver {

using KernelProto::kCapBase;
using KernelProto::kCapRead;
using KernelProto::kCapWrite;
using KernelProto::kDeviceName;
using KernelProto::kIoctlPing;
using KernelProto::kReplyMagic;
using KernelProto::ReadRequest;
using KernelProto::WriteReply;
using KernelProto::WriteRequest;
using KernelProto::kProtocolVersion;
using KernelProto::kRequestMagic;
using KernelProto::PingReply;
using KernelProto::PingRequest;

struct ProbeResult {
    bool present = false;
    DWORD error = 0;
    uint32_t version = 0;
    uint32_t capabilities = 0;
    std::wstring message;
};

// Opens the device and sends one ping. Cheap enough to call on a timer; every failure is a
// message rather than a silent false.
ProbeResult Probe();

}  // namespace Driver

}  // namespace Loader
