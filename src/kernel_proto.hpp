#pragma once

// Wire protocol between the optional ILLUMINATI kernel driver and both user-mode sides (the
// loader's probe and the overlay's memory client). The driver binary is NOT part of this
// repository, so every consumer must treat "no device / bad reply" as "kernel mode unavailable"
// rather than assuming the path works.
//
// Device object: \Device\Illuminati, user-mode path \\.\Illuminati.
// All IOCTLs are METHOD_BUFFERED with FILE_ANY_ACCESS.
//
//   ping  (0x800)  in  : PingRequest            out : PingReply
//   read  (0x801)  in  : ReadRequest            out : exactly `size` bytes of target memory
//   write (0x802)  in  : WriteRequest + payload out : WriteReply
//   base  (0x803)  in  : BaseRequest            out : BaseReply (optional, kCapBase)
//
// `base` is what makes kernel mode worth having: the main module of a running process. Without
// it the overlay still needs EnumProcessModules, which needs OpenProcess, which is the thing the
// driver exists to avoid. A driver that does not advertise kCapBase fails this IOCTL, and the
// overlay then keeps using the handle path instead of pretending the kernel path works.
//
// METHOD_BUFFERED shares one system buffer for input and output. For read the driver overwrites
// the request in that buffer with the target bytes and reports Information = size; for write the
// driver leaves the request alone and reports Information = sizeof(WriteReply).
//
// PingReply.magic must be kReplyMagic, otherwise the device is some unrelated object with the
// same name and every further call is refused.

#include <windows.h>
#include <winioctl.h>

#include <cstdint>

namespace KernelProto {

inline constexpr wchar_t kDeviceName[] = L"\\\\.\\Illuminati";
inline constexpr uint32_t kRequestMagic = 0x554C4C49;  // 'ILLU'
inline constexpr uint32_t kReplyMagic = 0x444F4D4B;    // 'KMOD'

// Bumped whenever a request layout changes. A driver with a lower version is refused by both sides.
inline constexpr uint32_t kProtocolVersion = 1;

inline constexpr DWORD kIoctlPing =
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS);
inline constexpr DWORD kIoctlRead =
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS);
inline constexpr DWORD kIoctlWrite =
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS);
inline constexpr DWORD kIoctlBase =
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS);

inline constexpr uint32_t kCapRead = 1u << 0;
inline constexpr uint32_t kCapWrite = 1u << 1;
inline constexpr uint32_t kCapBase = 1u << 2;

// Largest single transfer either side will ask for. Bigger requests are split by the caller or
// refused; the driver enforces the same ceiling.
inline constexpr uint32_t kMaxTransfer = 64u * 1024u;

struct PingRequest {
    uint32_t magic = kRequestMagic;
    uint32_t version = kProtocolVersion;
};

struct PingReply {
    uint32_t magic = 0;
    uint32_t version = 0;
    uint32_t capabilities = 0;
    uint32_t reserved = 0;
};

struct ReadRequest {
    uint32_t magic = kRequestMagic;
    uint32_t pid = 0;
    uint64_t address = 0;
    uint32_t size = 0;
    uint32_t reserved = 0;
};

struct WriteRequest {
    uint32_t magic = kRequestMagic;
    uint32_t pid = 0;
    uint64_t address = 0;
    uint32_t size = 0;
    uint32_t reserved = 0;
};

enum class WriteStatus : uint32_t {
    Ok = 0,
    BadRequest = 1,
    BadAddress = 2,
    ProcessGone = 3,
    Exception = 4,
    Truncated = 5,
};

struct WriteReply {
    uint32_t magic = kReplyMagic;
    uint32_t status = 0;
    uint32_t written = 0;
    uint32_t reserved = 0;
};

struct BaseRequest {
    uint32_t magic = kRequestMagic;
    uint32_t pid = 0;
};

enum class BaseStatus : uint32_t {
    Ok = 0,
    BadRequest = 1,
    ProcessGone = 2,
};

// Base and SizeOfImage of the process's main executable module, as the kernel's loader recorded
// them. base is a user-mode VA in that process.
struct BaseReply {
    uint32_t magic = kReplyMagic;
    uint32_t status = 0;
    uint64_t base = 0;
    uint64_t size = 0;
};

static_assert(sizeof(PingRequest) == 8);
static_assert(sizeof(PingReply) == 16);
static_assert(sizeof(ReadRequest) == 24);
static_assert(sizeof(WriteRequest) == 24);
static_assert(sizeof(WriteReply) == 16);

// driver/proto.h cannot include this header (it is kernel-side), so the codes are stated there as
// literals. These asserts are the link between the two: if either side drifts, the user-mode build
// fails here instead of every IOCTL returning STATUS_INVALID_DEVICE_REQUEST at runtime.
static_assert(kIoctlPing == 0x222000ul, "ping CTL code drifted from driver/proto.h");
static_assert(kIoctlRead == 0x222004ul, "read CTL code drifted from driver/proto.h");
static_assert(kIoctlWrite == 0x222008ul, "write CTL code drifted from driver/proto.h");
static_assert(kIoctlBase == 0x22200Cul, "base CTL code drifted from driver/proto.h");
static_assert(sizeof(BaseRequest) == 8);
static_assert(sizeof(BaseReply) == 24);

}  // namespace KernelProto
