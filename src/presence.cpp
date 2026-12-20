#include "presence.hpp"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <vector>

namespace {

std::wstring Widen(const std::string& text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (length <= 1) return {};
    std::wstring wide(static_cast<std::size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), length);
    return wide;
}

// Splits "https://host:port/path?query" into pieces WinHTTP wants. Only http/https.
bool ParseUrl(const std::string& url, std::wstring& host, std::wstring& path, bool& tls,
              unsigned short& port) {
    const std::string schemeHttps = "https://";
    const std::string schemeHttp = "http://";
    std::string rest;
    if (url.rfind(schemeHttps, 0) == 0) {
        tls = true;
        port = INTERNET_DEFAULT_HTTPS_PORT;
        rest = url.substr(schemeHttps.size());
    } else if (url.rfind(schemeHttp, 0) == 0) {
        tls = false;
        port = INTERNET_DEFAULT_HTTP_PORT;
        rest = url.substr(schemeHttp.size());
    } else {
        return false;
    }
    const std::size_t slash = rest.find('/');
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    std::string tail = slash == std::string::npos ? "/" : rest.substr(slash);
    if (authority.empty()) return false;
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
        const int parsed = std::atoi(authority.substr(colon + 1).c_str());
        if (parsed > 0 && parsed < 65536) port = static_cast<unsigned short>(parsed);
        authority = authority.substr(0, colon);
    }
    host = Widen(authority);
    path = Widen(tail);
    return !host.empty() && !path.empty();
}

// One HTTP request with short timeouts (the worker must never hang the tool's exit). Returns the
// response body on a 2xx status, empty otherwise.
std::string HttpRequest(const std::string& method, const std::string& url, const std::string& body,
                        std::size_t maxBytes, DWORD& statusOut) {
    statusOut = 0;
    std::wstring host;
    std::wstring path;
    bool tls = true;
    unsigned short port = INTERNET_DEFAULT_HTTPS_PORT;
    if (!ParseUrl(url, host, path, tls, port)) return {};

    HINTERNET session = WinHttpOpen(L"Mocha/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) return {};
    WinHttpSetTimeouts(session, 4000, 4000, 6000, 6000);

    HINTERNET connection = WinHttpConnect(session, host.c_str(), port, 0);
    if (connection == nullptr) {
        WinHttpCloseHandle(session);
        return {};
    }
    const std::wstring wideMethod = Widen(method);
    HINTERNET request = WinHttpOpenRequest(connection, wideMethod.c_str(), path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           tls ? WINHTTP_FLAG_SECURE : 0);
    if (request == nullptr) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return {};
    }

    const wchar_t* headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
    const DWORD bodyLength = static_cast<DWORD>(body.size());
    BOOL ok = WinHttpSendRequest(request, headers, static_cast<DWORD>(-1), body.empty() ? nullptr : (LPVOID)body.data(),
                                 bodyLength, bodyLength, 0);
    if (ok) ok = WinHttpReceiveResponse(request, nullptr);

    std::string response;
    if (ok) {
        DWORD status = 0;
        DWORD size = sizeof(status);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                                WINHTTP_NO_HEADER_INDEX)) {
            statusOut = status;
        }
        if (statusOut >= 200 && statusOut < 300) {
            for (;;) {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
                if (response.size() + available > maxBytes) break;
                std::vector<char> chunk(available);
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk.data(), available, &read) || read == 0) break;
                response.append(chunk.data(), read);
            }
        }
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return response;
}

// Pulls the first integer that follows `"key":` in a flat JSON body. Returns false if absent.
bool JsonInt(const std::string& text, const char* key, long long& out) {
    const std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n' ||
                                 text[pos] == '\r')) {
        ++pos;
    }
    if (pos >= text.size()) return false;
    char* end = nullptr;
    const long long value = std::strtoll(text.c_str() + pos, &end, 10);
    if (end == text.c_str() + pos) return false;
    out = value;
    return true;
}

// Stable per-machine id: FNV-1a over the computer and user names. Not a hardware serial and not
// sent anywhere unless a presence endpoint is configured.
std::string InstallId() {
    char computer[256]{};
    DWORD computerLength = sizeof(computer);
    GetComputerNameA(computer, &computerLength);
    char user[256]{};
    DWORD userLength = sizeof(user);
    GetUserNameA(user, &userLength);
    std::string seed(computer, computerLength);
    seed += '|';
    seed.append(user, userLength);
    unsigned long long hash = 0xCBF29CE484222325ull;
    for (unsigned char c : seed) {
        hash ^= c;
        hash *= 0x100000001B3ull;
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%016llx", hash);
    return buffer;
}

std::string FormatError(DWORD code) {
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "network error %lu", static_cast<unsigned long>(code));
    return buffer;
}

// Parses a server list answer: picks one entry whose `playing` < `maxPlayers` at random.
bool PickServer(const std::string& body, std::string& instanceId) {
    std::vector<std::string> candidates;
    std::size_t cursor = 0;
    for (;;) {
        const std::size_t idPos = body.find("\"id\":", cursor);
        if (idPos == std::string::npos) break;
        std::size_t quote = idPos + 5;
        while (quote < body.size() && body[quote] != '"') ++quote;
        if (quote >= body.size()) break;
        const std::size_t start = quote + 1;
        const std::size_t end = body.find('"', start);
        if (end == std::string::npos) break;
        const std::string id = body.substr(start, end - start);
        cursor = end + 1;
        // Field order inside a server object is not fixed; search the slice up to the next id.
        const std::size_t nextId = body.find("\"id\":", cursor);
        const std::string slice = body.substr(cursor, (nextId == std::string::npos ? body.size() : nextId) - cursor);
        long long playing = -1;
        long long maxPlayers = -1;
        if (!JsonInt(slice, "playing", playing) || !JsonInt(slice, "maxPlayers", maxPlayers)) continue;
        if (playing < 0 || maxPlayers <= 0 || playing >= maxPlayers) continue;
        if (id.size() < 8 || id.size() > 64) continue;
        bool guidLike = true;
        for (char c : id) {
            if (!std::isxdigit(static_cast<unsigned char>(c)) && c != '-') {
                guidLike = false;
                break;
            }
        }
        if (!guidLike) continue;
        candidates.push_back(id);
    }
    if (candidates.empty()) return false;
    srand(static_cast<unsigned>(GetTickCount() ^ GetCurrentProcessId()));
    instanceId = candidates[static_cast<std::size_t>(rand()) % candidates.size()];
    return true;
}

}  // namespace

Presence::~Presence() { Shutdown(); }

void Presence::Configure(const std::string& url, const std::string& version) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_url = url;
        m_version = version;
        m_status = url.empty() ? "not configured" : "connecting";
    }
    m_online.store(-1, std::memory_order_relaxed);
    if (m_thread.joinable()) {
        // Worker already running: it re-reads the url on its next pass.
        m_restart.store(true, std::memory_order_relaxed);
        return;
    }
    if (url.empty()) return;
    m_stop.store(false, std::memory_order_relaxed);
    m_restart.store(false, std::memory_order_relaxed);
    m_thread = std::thread(&Presence::Worker, this);
}

void Presence::Shutdown() {
    m_stop.store(true, std::memory_order_relaxed);
    if (m_thread.joinable()) m_thread.join();
}

void Presence::Tick(double sessionSeconds) {
    m_uptime.store(sessionSeconds, std::memory_order_relaxed);
}

std::string Presence::Status() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_status;
}

void Presence::RequestServerHop(long long placeId) {
    if (placeId <= 0) return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_hopMessage = "fetching server list";
        m_hopInstance.clear();
    }
    m_hopState.store(1, std::memory_order_relaxed);
    m_pendingHop.store(placeId, std::memory_order_relaxed);
    // The hop needs the worker alive even when presence has no endpoint configured.
    if (!m_thread.joinable()) {
        m_stop.store(false, std::memory_order_relaxed);
        m_thread = std::thread(&Presence::Worker, this);
    }
}

bool Presence::ConsumeHop(std::string& instanceId, std::string& message) {
    if (m_hopState.load(std::memory_order_relaxed) != 2) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    instanceId = m_hopInstance;
    message = m_hopMessage;
    m_hopState.store(0, std::memory_order_relaxed);
    return true;
}

void Presence::Worker() {
    using clock = std::chrono::steady_clock;
    auto lastHeartbeat = clock::now() - std::chrono::seconds(60);
    const bool startedForHop = true;
    (void)startedForHop;

    for (;;) {
        if (m_stop.load(std::memory_order_relaxed)) break;

        // ---- server hop request -------------------------------------------------------------
        const long long place = m_pendingHop.exchange(0, std::memory_order_relaxed);
        if (place > 0) {
            std::string chosen;
            std::string message;
            const std::string url = "https://games.roblox.com/v1/games/" + std::to_string(place) +
                                    "/servers/Public?sortOrder=Asc&limit=100&excludeFullGames=true";
            DWORD status = 0;
            const std::string body = HttpRequest("GET", url, "", 512 * 1024, status);
            if (body.empty()) {
                message = status != 0 ? "server list HTTP " + std::to_string(status)
                                      : "server list unreachable (network/DNS)";
            } else if (!PickServer(body, chosen)) {
                message = "no open public server found";
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_hopInstance = chosen;
                m_hopMessage = message;
            }
            m_hopState.store(2, std::memory_order_relaxed);
            continue;
        }

        // ---- presence heartbeat --------------------------------------------------------------
        std::string url;
        std::string version;
        bool haveUrl = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            url = m_url;
            version = m_version;
            haveUrl = !url.empty();
        }

        const auto now = clock::now();
        if (haveUrl && now - lastHeartbeat >= std::chrono::seconds(30)) {
            lastHeartbeat = now;
            char payload[256];
            std::snprintf(payload, sizeof(payload), "{\"id\":\"%s\",\"version\":\"%s\",\"uptime\":%d}",
                          InstallId().c_str(), version.c_str(),
                          static_cast<int>(m_uptime.load(std::memory_order_relaxed)));
            DWORD status = 0;
            const std::string body = HttpRequest("POST", url, payload, 8192, status);
            long long online = -1;
            bool ok = false;
            if (!body.empty()) {
                if (JsonInt(body, "online", online)) ok = true;
                if (!ok) {
                    // Bare integer body (a plain counter endpoint).
                    char* end = nullptr;
                    const long long value = std::strtoll(body.c_str(), &end, 10);
                    if (end != body.c_str()) {
                        online = value;
                        ok = true;
                    }
                }
            }
            std::lock_guard<std::mutex> lock(m_mutex);
            if (ok && online >= 0 && online < 100000000) {
                m_online.store(static_cast<int>(online), std::memory_order_relaxed);
                m_status = "live";
            } else if (status != 0) {
                m_status = "endpoint HTTP " + std::to_string(status);
            } else {
                m_status = "endpoint unreachable";
            }
        } else if (!haveUrl && m_status != "not configured") {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_status = "not configured";
            m_online.store(-1, std::memory_order_relaxed);
        }

        // Wake quickly after a restart/stop request, otherwise sleep in short steps.
        if (m_restart.exchange(false, std::memory_order_relaxed)) lastHeartbeat = clock::now() - std::chrono::seconds(60);
        for (int i = 0; i < 20 && !m_stop.load(std::memory_order_relaxed); ++i) {
            if (m_pendingHop.load(std::memory_order_relaxed) != 0) break;
            if (m_restart.load(std::memory_order_relaxed)) break;
            Sleep(50);
        }
        if (!haveUrl && m_pendingHop.load(std::memory_order_relaxed) == 0) {
            // Hops need the worker; when presence is off and nothing is pending, idle cheaply.
            Sleep(200);
        }
    }
}
