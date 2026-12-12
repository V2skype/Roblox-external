#include "updater.hpp"

#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <vector>

namespace {

// The build this binary was compiled as. A release tag newer than this (semantic, numeric) is
// offered as an update. Bump it together with the git tag that carries the release.
constexpr const char* kVersion = "1.0.0";
constexpr const char* kRepoOwner = "V2skype";
constexpr const char* kRepoName = "Roblox-external";
constexpr const char* kReleasesPage = "https://github.com/V2skype/Roblox-external/releases";
constexpr const char* kUserAgent = "ILLUMINATI-Updater/1.0";

std::wstring Widen(const std::string& text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (length <= 1) return {};
    std::wstring wide(static_cast<std::size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), length);
    return wide;
}

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return {};
    std::string narrow(static_cast<std::size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, narrow.data(), length, nullptr, nullptr);
    return narrow;
}

std::wstring ExePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) return {};
        if (length < path.size()) {
            path.resize(length);
            return path;
        }
        if (path.size() > 32768) return {};
        path.resize(path.size() * 2);
    }
}

std::wstring TempPath(const wchar_t* name) {
    wchar_t folder[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, folder);
    if (length == 0) return {};
    std::wstring path(folder);
    path += name;
    return path;
}

// ---- HTTP (WinHTTP) ------------------------------------------------------------------------------

// A single GET. `maxBytes` bounds the body so an HTML error page or a hostile mirror cannot make
// the updater allocate without limit. Returns the body on a 2xx status, empty otherwise.
std::string HttpGet(const std::wstring& host, const std::wstring& path, bool tls, std::size_t maxBytes,
                    const std::wstring& outFile, std::atomic<float>* progress = nullptr,
                    long long expectSize = 0) {
    std::string body;
    HINTERNET session = WinHttpOpen(Widen(kUserAgent).c_str(),
                                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) return body;

    HINTERNET connection = WinHttpConnect(session, host.c_str(), tls ? INTERNET_DEFAULT_HTTPS_PORT
                                                                   : INTERNET_DEFAULT_HTTP_PORT,
                                          0);
    if (connection == nullptr) {
        WinHttpCloseHandle(session);
        return body;
    }

    DWORD flags = tls ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (request == nullptr) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return body;
    }

    std::wstring headers = L"Accept: application/vnd.github+json\r\n";
    BOOL ok = WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA,
                                 0, 0, 0);
    if (ok) ok = WinHttpReceiveResponse(request, nullptr);

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (ok) {
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
                            WINHTTP_NO_HEADER_INDEX);
    }
    if (!ok || statusCode < 200 || statusCode >= 300) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return body;
    }

    HANDLE file = INVALID_HANDLE_VALUE;
    if (!outFile.empty()) {
        file = CreateFileW(outFile.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            WinHttpCloseHandle(request);
            WinHttpCloseHandle(connection);
            WinHttpCloseHandle(session);
            return body;
        }
    }

    long long total = 0;
    bool overflow = false;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
        std::vector<char> chunk(available);
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), available, &read) || read == 0) break;
        total += read;
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (!WriteFile(file, chunk.data(), read, &written, nullptr) || written != read) {
                overflow = true;
                break;
            }
        } else {
            if (static_cast<std::size_t>(total) > maxBytes) {
                overflow = true;
                break;
            }
            body.append(chunk.data(), read);
        }
        if (progress != nullptr && expectSize > 0) {
            progress->store(static_cast<float>(std::min(1.0, static_cast<double>(total) / expectSize)),
                            std::memory_order_relaxed);
        }
    }

    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);

    if (overflow) {
        if (!outFile.empty()) DeleteFileW(outFile.c_str());
        if (progress != nullptr) progress->store(0.0f, std::memory_order_relaxed);
        return {};
    }
    return body;
}

// ---- minimal JSON field extraction ---------------------------------------------------------------

// Finds `"key"` and returns the raw string value, honouring \" and \\ escapes. Returns empty when
// the key is absent or its value is not a string.
std::string JsonString(const std::string& json, const std::string& key, std::size_t from = 0) {
    const std::string needle = "\"" + key + "\"";
    std::size_t pos = json.find(needle, from);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos);
    if (pos == std::string::npos) return {};
    std::string out;
    for (++pos; pos < json.size(); ++pos) {
        const char c = json[pos];
        if (c == '"') break;
        if (c == '\\' && pos + 1 < json.size()) {
            const char next = json[++pos];
            switch (next) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case 'u': pos += 4; break;  // skip the code point; the body is display text only
                default: out.push_back(next); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return out;
}

long long JsonNumber(const std::string& json, const std::string& key, std::size_t from = 0) {
    const std::string needle = "\"" + key + "\"";
    std::size_t pos = json.find(needle, from);
    if (pos == std::string::npos) return 0;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return 0;
    for (++pos; pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])); ++pos) {
    }
    long long value = 0;
    bool any = false;
    while (pos < json.size() && std::isdigit(static_cast<unsigned char>(json[pos]))) {
        value = value * 10 + (json[pos] - '0');
        any = true;
        ++pos;
    }
    return any ? value : 0;
}

std::vector<int> ParseVersion(const std::string& text) {
    std::vector<int> parts;
    std::string current;
    for (char c : text) {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            current.push_back(c);
        } else if (c == '.' || c == '-' || c == '+') {
            parts.push_back(current.empty() ? 0 : std::atoi(current.c_str()));
            current.clear();
            if (c != '.') break;
        }
    }
    if (!current.empty()) parts.push_back(std::atoi(current.c_str()));
    while (parts.size() < 3) parts.push_back(0);
    return parts;
}

int CompareVersion(const std::string& a, const std::string& b) {
    const std::vector<int> va = ParseVersion(a);
    const std::vector<int> vb = ParseVersion(b);
    const std::size_t count = std::max(va.size(), vb.size());
    for (std::size_t i = 0; i < count; ++i) {
        const int x = i < va.size() ? va[i] : 0;
        const int y = i < vb.size() ? vb[i] : 0;
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

}  // namespace

Updater::Updater() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_status.currentVersion = kVersion;
}

Updater::~Updater() {
    m_stop.store(true);
    m_wake.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

void Updater::Start() {
    if (m_started) return;
    m_started = true;
    m_thread = std::thread(&Updater::Loop, this);
}

void Updater::CheckNow() {
    m_checkRequested.store(true);
    m_wake.notify_all();
}

bool Updater::OpenReleasesPage() {
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", Widen(kReleasesPage).c_str(), nullptr,
                                           nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

Updater::Status Updater::Snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_status;
}

void Updater::SetState(State state, const std::string& message) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_status.state = state;
    m_status.message = message;
}

void Updater::SetStatus(const Status& status) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_status = status;
}

void Updater::SetProgress(float value) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_status.progress = value;
}

void Updater::Loop() {
    // First check runs immediately, then every 30 minutes or on demand.
    auto next = std::chrono::steady_clock::now();
    for (;;) {
        if (m_stop.load()) break;

        const bool dueForCheck = std::chrono::steady_clock::now() >= next;
        if (m_checkRequested.exchange(false) || dueForCheck) {
            CheckReleases();
            next = std::chrono::steady_clock::now() + std::chrono::minutes(30);
        }
        if (m_installRequested.exchange(false)) Install();

        std::unique_lock<std::mutex> lock(m_wakeMutex);
        m_wake.wait_for(lock, std::chrono::seconds(2), [this] {
            return m_stop.load() || m_checkRequested.load() || m_installRequested.load();
        });
    }
}

void Updater::CheckReleases() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_status.state = State::Checking;
        m_status.message = "checking for updates";
    }

    const std::wstring host = Widen("api.github.com");
    const std::wstring path =
        Widen(std::string("/repos/") + kRepoOwner + "/" + kRepoName + "/releases/latest");
    const std::string json = HttpGet(host, path, true, 512 * 1024, {});

    Status status;
    status.currentVersion = kVersion;

    if (json.empty()) {
        status.state = State::Failed;
        status.message = "could not reach GitHub";
        SetStatus(status);
        return;
    }

    std::string tag = JsonString(json, "tag_name");
    if (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) tag.erase(tag.begin());
    status.latestVersion = tag;
    status.releaseName = JsonString(json, "name");

    std::string body = JsonString(json, "body");
    if (body.size() > 800) body.resize(800);
    status.notes = body;

    status.lastChecked = static_cast<double>(GetTickCount64()) * 0.001;

    if (tag.empty()) {
        status.state = State::Failed;
        status.message = "release has no tag";
        SetStatus(status);
        return;
    }

    // Locate the exe asset: the first browser_download_url whose file name ends in .exe.
    std::size_t searchFrom = 0;
    while (true) {
        const std::size_t urlPos = json.find("\"browser_download_url\"", searchFrom);
        if (urlPos == std::string::npos) break;
        const std::string url = JsonString(json, "browser_download_url", urlPos);
        searchFrom = urlPos + 1;
        if (url.empty()) continue;
        std::string lower = url;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.size() < 4 || lower.compare(lower.size() - 4, 4, ".exe") != 0) continue;
        status.assetUrl = url;
        status.assetName = url.substr(url.find_last_of('/') + 1);
        status.hasAsset = true;
        // The size lives in the same asset object, after the name but before the next asset.
        const std::size_t sizePos = json.find("\"size\"", urlPos);
        const std::size_t nextAsset = json.find("\"browser_download_url\"", urlPos + 1);
        if (sizePos != std::string::npos && (nextAsset == std::string::npos || sizePos < nextAsset))
            status.assetSize = JsonNumber(json, "size", urlPos);
        break;
    }

    if (CompareVersion(status.latestVersion, kVersion) > 0) {
        status.state = State::Available;
        status.message = "update " + status.latestVersion + " available";
    } else {
        status.state = State::UpToDate;
        status.message = "up to date (" + std::string(kVersion) + ")";
    }
    SetStatus(status);
}

void Updater::Install() {
    Status status = Snapshot();
    if (status.state != State::Available || !status.hasAsset) {
        SetState(State::Failed, "nothing to install");
        return;
    }

    SetState(State::Downloading, "downloading " + status.assetName);
    m_progress.store(0.0f);

    const std::wstring staged = TempPath(L"illuminati_update_new.exe");
    if (staged.empty()) {
        SetState(State::Failed, "no temp path");
        return;
    }
    DeleteFileW(staged.c_str());

    // The API serves the asset from a redirect to objects.githubusercontent.com; WinHTTP follows
    // redirects by default, so the request is issued against the API host and the redirect handled.
    const std::wstring host = Widen("api.github.com");
    const std::wstring path = Widen(status.assetUrl);
    // assetUrl is absolute; strip scheme+host for the path component.
    std::wstring requestPath = path;
    const std::size_t schemeEnd = requestPath.find(L"://");
    if (schemeEnd != std::wstring::npos) {
        const std::size_t slash = requestPath.find(L'/', schemeEnd + 3);
        if (slash != std::wstring::npos) requestPath = requestPath.substr(slash);
    }

    const std::string result =
        HttpGet(host, requestPath, true, static_cast<std::size_t>(256 * 1024 * 1024), staged,
                &m_progress, status.assetSize);

    // A file download returns an empty body even on success; validate the file itself.
    HANDLE file = CreateFileW(staged.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetState(State::Failed, "download failed");
        return;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    unsigned char header[2]{};
    DWORD read = 0;
    ReadFile(file, header, 2, &read, nullptr);
    CloseHandle(file);

    if (read != 2 || header[0] != 'M' || header[1] != 'Z') {
        DeleteFileW(staged.c_str());
        SetState(State::Failed, "downloaded file is not a PE image");
        return;
    }
    if (size.QuadPart < 64 * 1024) {
        DeleteFileW(staged.c_str());
        SetState(State::Failed, "downloaded file is too small");
        return;
    }
    if (status.assetSize > 0 && size.QuadPart != status.assetSize) {
        DeleteFileW(staged.c_str());
        SetState(State::Failed, "downloaded file size does not match the release");
        return;
    }

    m_progress.store(1.0f);

    // Stage the swap: a detached cmd waits for this process to exit (Windows keeps the image
    // locked while it runs), copies the new binary over it, then relaunches.
    const std::wstring exe = ExePath();
    if (exe.empty()) {
        SetState(State::Failed, "cannot locate the running exe");
        return;
    }
    const std::wstring script = TempPath(L"illuminati_update.cmd");
    const DWORD pid = GetCurrentProcessId();

    std::wstring body;
    body += L"@echo off\r\n";
    body += L":wait\r\n";
    body += L"tasklist /FI \"PID eq " + std::to_wstring(pid) + L"\" 2>nul | find \"" +
            std::to_wstring(pid) + L"\" >nul\r\n";
    body += L"if not errorlevel 1 (\r\n";
    body += L"  timeout /t 1 /nobreak >nul\r\n";
    body += L"  goto wait\r\n";
    body += L")\r\n";
    body += L"copy /Y \"" + staged + L"\" \"" + exe + L"\" >nul\r\n";
    body += L"start \"\" \"" + exe + L"\"\r\n";
    body += L"del \"%~f0\"\r\n";

    HANDLE scriptFile = CreateFileW(script.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (scriptFile == INVALID_HANDLE_VALUE) {
        SetState(State::Failed, "cannot write the update script");
        return;
    }
    const std::string narrow = Narrow(body);
    DWORD written = 0;
    WriteFile(scriptFile, narrow.data(), static_cast<DWORD>(narrow.size()), &written, nullptr);
    CloseHandle(scriptFile);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::wstring command = L"cmd.exe /c \"" + script + L"\"";
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');
    if (!CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &startup, &process)) {
        SetState(State::Failed, "cannot start the update script");
        return;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    m_restart.store(true);
    SetState(State::ReadyToRestart, "update staged, restarting");
}

bool Updater::DownloadAndApply() {
    Status status = Snapshot();
    if (status.state != State::Available || !status.hasAsset) return false;
    m_installRequested.store(true);
    m_wake.notify_all();
    return true;
}
