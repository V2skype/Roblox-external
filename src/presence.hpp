#pragma once

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>

// Online presence counter and server-hop lookup. All network traffic runs on a worker thread so
// the frame loop never blocks on DNS or TLS; the game loop only reads cached state.
//
// Presence endpoint contract (configured with `presence_url` in mocha.ini, or the Online URL row
// in Options -> Session):
//   POST <url>  body: {"id":"<install id>","version":"<build>","uptime":<seconds>}
//   answer:     {"online": 1234}   (a bare integer body is also accepted)
// With no endpoint set, Online() stays -1 and the UI shows "--" instead of inventing a number.
class Presence {
public:
    Presence() = default;
    ~Presence();
    Presence(const Presence&) = delete;
    Presence& operator=(const Presence&) = delete;

    // Starts the worker. `url` may be empty (heartbeat disabled); call again when the URL changes.
    void Configure(const std::string& url, const std::string& version);
    void Shutdown();

    // Called once per frame with the current session seconds; only updates the cached uptime.
    void Tick(double sessionSeconds);

    // Number of people running the tool right now. -1 = unknown (no endpoint, or no answer yet).
    int Online() const { return m_online.load(std::memory_order_relaxed); }
    std::string Status() const;

    // Server hop: fetch the public server list for `placeId`, pick a non-full server and hand back
    // its job id. Poll ConsumeHop() from the frame loop; it flips back to false when consumed.
    void RequestServerHop(long long placeId);
    bool HopWorking() const { return m_hopState.load(std::memory_order_relaxed) == 1; }
    // True once when the hop finished. On success `instanceId` is the job id to join and `message`
    // is empty; on failure `instanceId` is empty and `message` says why.
    bool ConsumeHop(std::string& instanceId, std::string& message);

private:
    void Worker();

    mutable std::mutex m_mutex;
    std::string m_url;
    std::string m_version;
    std::string m_status = "not configured";
    std::string m_hopMessage;
    std::string m_hopInstance;
    long long m_hopPlace = 0;

    std::atomic<int> m_online{-1};
    std::atomic<int> m_hopState{0};  // 0 idle, 1 working, 2 done
    std::atomic<long long> m_pendingHop{0};
    std::atomic<double> m_uptime{0.0};
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_restart{false};
    std::thread m_thread;
};
