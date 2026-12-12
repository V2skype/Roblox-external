#pragma once

// Kernel-side copy of the wire protocol. src/kernel_proto.hpp is the user-mode authority; this
// file must stay byte-identical in layout, and the C_ASSERTs below are what makes a divergence a
// build error instead of a silent STATUS_BUFFER_TOO_SMALL at runtime.
//
// Every value here is derived from the same CTL_CODE the overlay uses:
//   CTL_CODE(FILE_DEVICE_UNKNOWN, function, METHOD_BUFFERED, FILE_ANY_ACCESS)
//   = (0x22 << 16) | (0 << 14) | (function << 2) | 0
// so the base 0x800 maps to 0x222000 and each following function adds 4.

#include <ntddk.h>

#define ILL_REQUEST_MAGIC 0x554C4C49u  // 'ILLU'
#define ILL_REPLY_MAGIC 0x444F4D4Bu    // 'KMOD'
#define ILL_PROTOCOL_VERSION 1u

#define ILL_CTL(function) ((ULONG)((0x22UL << 16) | (((ULONG)(function)) << 2)))

#define ILL_CTL_PING ILL_CTL(0x800UL)
#define ILL_CTL_READ ILL_CTL(0x801UL)
#define ILL_CTL_WRITE ILL_CTL(0x802UL)
#define ILL_CTL_BASE ILL_CTL(0x803UL)

// Must match KernelProto::kCap* exactly.
#define ILL_CAP_READ 0x1u
#define ILL_CAP_WRITE 0x2u
#define ILL_CAP_BASE 0x4u
#define ILL_CAPABILITIES (ILL_CAP_READ | ILL_CAP_WRITE | ILL_CAP_BASE)

// Largest single transfer. The overlay splits larger reads/writes before calling.
#define ILL_MAX_TRANSFER (64u * 1024u)

typedef struct _ILL_PING_REQUEST {
    ULONG magic;
    ULONG version;
} ILL_PING_REQUEST;

typedef struct _ILL_PING_REPLY {
    ULONG magic;
    ULONG version;
    ULONG capabilities;
    ULONG reserved;
} ILL_PING_REPLY;

typedef struct _ILL_READ_REQUEST {
    ULONG magic;
    ULONG pid;
    ULONGLONG address;
    ULONG size;
    ULONG reserved;
} ILL_READ_REQUEST;

typedef struct _ILL_WRITE_REQUEST {
    ULONG magic;
    ULONG pid;
    ULONGLONG address;
    ULONG size;
    ULONG reserved;
} ILL_WRITE_REQUEST;

typedef struct _ILL_WRITE_REPLY {
    ULONG magic;
    ULONG status;
    ULONG written;
    ULONG reserved;
} ILL_WRITE_REPLY;

#define ILL_WRITE_OK 0u
#define ILL_WRITE_BAD_REQUEST 1u
#define ILL_WRITE_BAD_ADDRESS 2u
#define ILL_WRITE_PROCESS_GONE 3u
#define ILL_WRITE_EXCEPTION 4u
#define ILL_WRITE_TRUNCATED 5u

typedef struct _ILL_BASE_REQUEST {
    ULONG magic;
    ULONG pid;
} ILL_BASE_REQUEST;

typedef struct _ILL_BASE_REPLY {
    ULONG magic;
    ULONG status;
    ULONGLONG base;
    ULONGLONG size;
} ILL_BASE_REPLY;

#define ILL_BASE_OK 0u
#define ILL_BASE_BAD_REQUEST 1u
#define ILL_BASE_PROCESS_GONE 2u

C_ASSERT(sizeof(ILL_PING_REQUEST) == 8);
C_ASSERT(sizeof(ILL_PING_REPLY) == 16);
C_ASSERT(sizeof(ILL_READ_REQUEST) == 24);
C_ASSERT(sizeof(ILL_WRITE_REQUEST) == 24);
C_ASSERT(sizeof(ILL_WRITE_REPLY) == 16);
C_ASSERT(sizeof(ILL_BASE_REQUEST) == 8);
C_ASSERT(sizeof(ILL_BASE_REPLY) == 24);

C_ASSERT(ILL_CTL_PING == 0x222000UL);
C_ASSERT(ILL_CTL_READ == 0x222004UL);
C_ASSERT(ILL_CTL_WRITE == 0x222008UL);
C_ASSERT(ILL_CTL_BASE == 0x22200CUL);

// Addresses below the null page are never valid user-mode addresses, and anything above
// 0x7FFFFFFFFFFF is kernel space, which this driver refuses to touch even if the caller asks.
#define ILL_MIN_USER_ADDRESS 0x10000ull
#define ILL_MAX_USER_ADDRESS 0x00007FFFFFFFFFFFull
