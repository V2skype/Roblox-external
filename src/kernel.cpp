#include "kernel.hpp"

#include "kernel_proto.hpp"

#include <cstring>
#include <vector>

namespace {

// 64 KB is the protocol ceiling; a larger caller request is split into sequential transfers so a
// big read (a character's part list, say) still works through the same IOCTL.
constexpr std::size_t kChunk = KernelProto::kMaxTransfer;

}  // namespace

KernelMemory::~KernelMemory() { Close(); }

bool KernelMemory::Open() {
    Close();
    m_message.clear();
    m_lastError.clear();

    m_device = CreateFileW(KernelProto::kDeviceName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (m_device == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            m_message = L"kernel driver not loaded";
        } else if (error == ERROR_ACCESS_DENIED) {
            m_message = L"kernel driver present but access denied (run as admin)";
        } else {
            m_message = L"kernel driver open failed (error " + std::to_wstring(error) + L")";
        }
        return false;
    }

    KernelProto::PingRequest request{};
    KernelProto::PingReply reply{};
    DWORD returned = 0;
    if (!DeviceIoControl(m_device, KernelProto::kIoctlPing, &request, sizeof(request), &reply,
                         sizeof(reply), &returned, nullptr)) {
        m_message = L"kernel driver did not answer the ping (error " +
                    std::to_wstring(GetLastError()) + L")";
        Close();
        return false;
    }
    if (returned < sizeof(reply) || reply.magic != KernelProto::kReplyMagic) {
        m_message = L"device \\\\.\\Illuminati is not this driver (bad reply magic)";
        Close();
        return false;
    }
    if (reply.version < KernelProto::kProtocolVersion) {
        m_message = L"kernel driver protocol v" + std::to_wstring(reply.version) +
                    L" is older than v" + std::to_wstring(KernelProto::kProtocolVersion);
        Close();
        return false;
    }
    if ((reply.capabilities & KernelProto::kCapRead) == 0 ||
        (reply.capabilities & KernelProto::kCapWrite) == 0) {
        m_message = L"kernel driver does not offer read+write (caps 0x" +
                    std::to_wstring(reply.capabilities) + L")";
        Close();
        return false;
    }

    m_version = reply.version;
    m_capabilities = reply.capabilities;
    m_message = L"kernel driver v" + std::to_wstring(reply.version) + L" ready";
    return true;
}

void KernelMemory::Close() {
    if (m_device != INVALID_HANDLE_VALUE) {
        CloseHandle(m_device);
        m_device = INVALID_HANDLE_VALUE;
    }
}

bool KernelMemory::QueryBase(DWORD pid, uintptr_t& base, std::size_t& size) {
    base = 0;
    size = 0;
    if (!IsOpen()) {
        m_lastError = L"kernel device not open";
        return false;
    }
    if (!CanQueryBase()) {
        m_lastError = L"kernel driver does not implement the base query (caps 0x" +
                      std::to_wstring(m_capabilities) + L")";
        return false;
    }
    if (pid == 0) {
        m_lastError = L"refused base query: bad pid";
        return false;
    }

    KernelProto::BaseRequest request{};
    request.pid = pid;
    KernelProto::BaseReply reply{};
    DWORD returned = 0;
    if (!DeviceIoControl(m_device, KernelProto::kIoctlBase, &request, sizeof(request), &reply,
                         sizeof(reply), &returned, nullptr)) {
        m_lastError = L"kernel base query failed (error " + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    if (returned < sizeof(reply) || reply.magic != KernelProto::kReplyMagic) {
        m_lastError = L"kernel base query: bad reply";
        return false;
    }
    if (reply.status != static_cast<uint32_t>(KernelProto::BaseStatus::Ok)) {
        m_lastError = reply.status == static_cast<uint32_t>(KernelProto::BaseStatus::ProcessGone)
                          ? L"kernel base query: process gone"
                          : L"kernel base query refused (status " +
                                std::to_wstring(reply.status) + L")";
        return false;
    }
    if (reply.base < 0x10000ull || reply.base > 0x00007FFFFFFFFFFFull || reply.size == 0 ||
        reply.size > 0x40000000ull) {
        m_lastError = L"kernel base query returned an implausible module";
        return false;
    }

    base = static_cast<uintptr_t>(reply.base);
    size = static_cast<std::size_t>(reply.size);
    m_lastError.clear();
    return true;
}

bool KernelMemory::Read(DWORD pid, uintptr_t address, void* out, std::size_t size) const {
    if (!IsOpen()) {
        m_lastError = L"kernel device not open";
        return false;
    }
    if (pid == 0 || address < 0x10000ull || address > 0x00007FFFFFFFFFFFull || out == nullptr ||
        size == 0) {
        m_lastError = L"refused read: bad arguments";
        return false;
    }

    auto* cursor = static_cast<unsigned char*>(out);
    std::size_t remaining = size;
    uintptr_t current = address;
    while (remaining > 0) {
        const std::size_t chunk = remaining < kChunk ? remaining : kChunk;
        KernelProto::ReadRequest request{};
        request.pid = pid;
        request.address = current;
        request.size = static_cast<uint32_t>(chunk);

        std::vector<unsigned char> reply(chunk);
        DWORD returned = 0;
        if (!DeviceIoControl(m_device, KernelProto::kIoctlRead, &request, sizeof(request),
                             reply.data(), static_cast<DWORD>(chunk), &returned, nullptr)) {
            m_lastError = L"kernel read failed at 0x" + std::to_wstring(current) + L" (error " +
                          std::to_wstring(GetLastError()) + L")";
            return false;
        }
        if (returned != chunk) {
            m_lastError = L"short kernel read at 0x" + std::to_wstring(current);
            return false;
        }
        std::memcpy(cursor, reply.data(), chunk);
        cursor += chunk;
        current += chunk;
        remaining -= chunk;
    }
    m_lastError.clear();
    return true;
}

bool KernelMemory::Write(DWORD pid, uintptr_t address, const void* data, std::size_t size) const {
    if (!IsOpen()) {
        m_lastError = L"kernel device not open";
        return false;
    }
    if (pid == 0 || address < 0x10000ull || address > 0x00007FFFFFFFFFFFull || data == nullptr ||
        size == 0) {
        m_lastError = L"refused write: bad arguments";
        return false;
    }

    auto* cursor = static_cast<const unsigned char*>(data);
    std::size_t remaining = size;
    uintptr_t current = address;
    while (remaining > 0) {
        const std::size_t chunk = remaining < kChunk ? remaining : kChunk;

        std::vector<unsigned char> request(sizeof(KernelProto::WriteRequest) + chunk);
        auto* header = reinterpret_cast<KernelProto::WriteRequest*>(request.data());
        header->pid = pid;
        header->address = current;
        header->size = static_cast<uint32_t>(chunk);
        std::memcpy(request.data() + sizeof(KernelProto::WriteRequest), cursor, chunk);

        KernelProto::WriteReply reply{};
        DWORD returned = 0;
        if (!DeviceIoControl(m_device, KernelProto::kIoctlWrite, request.data(),
                             static_cast<DWORD>(request.size()), &reply, sizeof(reply), &returned,
                             nullptr)) {
            m_lastError = L"kernel write failed at 0x" + std::to_wstring(current) + L" (error " +
                          std::to_wstring(GetLastError()) + L")";
            return false;
        }
        if (returned < sizeof(reply) || reply.magic != KernelProto::kReplyMagic ||
            reply.status != static_cast<uint32_t>(KernelProto::WriteStatus::Ok) ||
            reply.written != chunk) {
            m_lastError = L"kernel write refused at 0x" + std::to_wstring(current) +
                          L" (status " + std::to_wstring(reply.status) + L")";
            return false;
        }

        cursor += chunk;
        current += chunk;
        remaining -= chunk;
    }
    m_lastError.clear();
    return true;
}
