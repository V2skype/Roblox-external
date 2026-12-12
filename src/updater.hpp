#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

// Checks the GitHub release feed for a newer build and can install it in place.
//
// One worker thread owns every network operation; the UI only ever reads a copy of the status
// under a mutex, so a slow or failing request cannot stall a frame. The swap itself is done by a
// detached cmd script: Windows keeps the image file locked while this process lives, so the new
// binary is staged in %TEMP% and copied over the old one once the process has exited.
//
// Nothing is written unless the downloaded file passes validation (size match when the release
// reports one, non-trivial length, PE "MZ" header), so a truncated download or an HTML error page
// saved as .exe is rejected instead of replacing a working build.
class Updater {
public:
    enum class State {
        Idle,           // no check run yet
        Checking,       // request in flight
        UpToDate,       // newest release is not newer than kVersion
        Available,      // a newer release exists
        Downloading,    // asset transfer in progress
        ReadyToRestart, // staged; this process is about to exit for the swap
        Failed,
    };

    struct Status {
        State state = State::Idle;
        std::string message;
        std::string currentVersion;
        std::string latestVersion;   // tag without a leading "v"
        std::string releaseName;
        std::string notes;          // release body, truncated
        std::string assetName;
        std::string assetUrl;       // browser_download_url of the exe asset, empty when absent
        long long assetSize = 0;    // 0 when the release does not report one
        float progress = 0.0f;      // 0..1 while Downloading
        double lastChecked = -1.0;  // unix seconds, -1 = never
        bool hasAsset = false;
    };

    Updater();
    ~Updater();

    Updater(const Updater&) = delete;
    Updater& operator=(const Updater&) = delete;

    // Starts the worker; the first check runs immediately, then every 30 minutes.
    void Start();

    // Queues another check. Safe to call repeatedly: one request is in flight at a time.
    void CheckNow();

    // Stages the release asset next to this binary and starts the replace script. Returns false
    // when there is nothing installable (no newer release, or the release has no exe asset).
    bool DownloadAndApply();

    Status Snapshot() const;

    // True once the replace script has been started; the caller should leave its frame loop.
    bool RestartScheduled() const { return m_restart.load(std::memory_order_relaxed); }

    // Opens the releases page in the default browser. Static so the UI can offer it even before
    // a check has run.
    static bool OpenReleasesPage();

private:
    void Loop();
    void CheckReleases();
    void Install();

    void SetState(State state, const std::string& message);
    void SetStatus(const Status& status);
    void SetProgress(float value);

    mutable std::mutex m_mutex;
    Status m_status;

    std::thread m_thread;
    std::condition_variable m_wake;
    std::mutex m_wakeMutex;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_checkRequested{false};
    std::atomic<bool> m_installRequested{false};
    std::atomic<bool> m_restart{false};
    std::atomic<float> m_progress{0.0f};
    bool m_started = false;
};
