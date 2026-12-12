#include "app.hpp"

#include "crashlog.hpp"

#include <windows.h>
#include <shellapi.h>
#include <timeapi.h>

#include <string>

namespace {

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    if (size > 0) {
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                            out.data(), size, nullptr, nullptr);
    }
    return out;
}

struct DiagRequest {
    bool requested = false;
    std::string path;
    float seconds = 3.0f;
    // --preview: draw the menu over the desktop with no client attached, for UI review.
    bool preview = false;
    // --mode kernel: the loader's kernel choice. Refused at InitCore unless the driver answers.
    bool kernelMode = false;
};

// roblox_external.exe --diag <file> [seconds]
// Attaches, runs the refresh path for a few seconds, writes the diagnostics report and
// exits without creating the overlay window. Nothing is written to the game.
DiagRequest ParseCommandLine() {
    DiagRequest request;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) return request;
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--diag") == 0) {
            request.requested = true;
            if (i + 1 < argc) request.path = Narrow(std::wstring(argv[++i]));
            // Only a bare number is the duration. _wtof("--mode") is 0, which used to pass the
            // range check and swallow the flag that followed it.
            if (i + 1 < argc && argv[i + 1][0] != L'-') {
                const double seconds = _wtof(argv[i + 1]);
                if (seconds >= 0.0 && seconds <= 120.0) {
                    request.seconds = static_cast<float>(seconds);
                    ++i;
                }
            }
        } else if (_wcsicmp(argv[i], L"--diag-seconds") == 0 && i + 1 < argc) {
            const double seconds = _wtof(argv[++i]);
            if (seconds >= 0.0 && seconds <= 120.0) request.seconds = static_cast<float>(seconds);
        } else if (_wcsicmp(argv[i], L"--preview") == 0) {
            request.preview = true;
        } else if (_wcsicmp(argv[i], L"--mode") == 0 && i + 1 < argc) {
            request.kernelMode = _wcsicmp(argv[++i], L"kernel") == 0;
        }
    }
    LocalFree(argv);
    return request;
}

int RunDiag(const DiagRequest& request) {
    App app;
    app.SetMemoryMode(request.kernelMode);
    if (!app.InitCore()) {
        // The reason matters in diagnostics mode: a refused kernel mode is a different failure
        // from a broken config, and it is the one the loader's flag can produce.
        const std::string reason = Narrow(app.LastError());
        std::printf("InitCore failed: %s\n", reason.empty() ? "no reason reported" : reason.c_str());
        return 1;
    }
    const std::string path =
        request.path.empty() ? "roblox_external_diagnostics.txt" : request.path;
    const bool written = app.DumpState(path, request.seconds);
    std::printf("%s: %s\n", written ? "wrote" : "could not write", path.c_str());
    return written ? 0 : 1;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    CrashLog::Init();
    CrashLog::Note("start");
    const bool perMonitor =
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != FALSE;
    CrashLog::Notef("dpi context: %s", perMonitor ? "per-monitor v2" : "fallback");
    if (!perMonitor) SetProcessDPIAware();
    timeBeginPeriod(1);

    const DiagRequest diag = ParseCommandLine();
    if (diag.requested) {
        CrashLog::Notef("diagnostics mode, %s, %.1f s", diag.path.c_str(), diag.seconds);
        const int code = RunDiag(diag);
        CrashLog::Notef("diagnostics mode finished (%d)", code);
        timeEndPeriod(1);
        return code;
    }

    App app;
    app.SetMemoryMode(diag.kernelMode);
    app.SetUiPreview(diag.preview);
    int result = 0;
    if (!app.Init(instance)) {
        const std::wstring error = app.LastError();
        CrashLog::Note("Init failed; message box shown");
        CrashLog::Notef("Init error: %s", Narrow(error).c_str());
        MessageBoxW(nullptr, error.c_str(), L"Roblox External", MB_OK | MB_ICONERROR);
        result = 1;
    } else {
        CrashLog::Note("Init ok, entering frame loop");
        result = app.Run();
        CrashLog::Notef("frame loop ended (code %d)", result);
    }

    timeEndPeriod(1);
    CrashLog::Note("exit");
    return result;
}
