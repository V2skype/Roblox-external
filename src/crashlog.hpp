#pragma once

#include <string>

// Startup and crash evidence, so "it closes instantly" always leaves a file behind.
//
// Init() writes a header (time, pid, exe path, loaded offset table) and installs:
//   * a top-level unhandled exception filter (writes the faulting address and the module
//     it belongs to, then shows a message box unless a debugger is attached)
//   * a std::terminate handler for uncaught C++ exceptions
// The file is flushed on every Note(), so a hard crash still leaves the last stage that
// was reached. Nothing here touches game memory; it only answers "where did it stop".
namespace CrashLog {

// Creates/truncates the log next to the executable and installs the handlers.
// Safe to call once, first thing in main.
void Init();

// Appends "<ms> <text>" and flushes.
void Note(const char* text);

// Appends a formatted line, e.g. Notef("offset table %s", build).
void Notef(const char* format, ...);

// Full path of the log file, for the message box and the README.
std::string Path();

}  // namespace CrashLog
