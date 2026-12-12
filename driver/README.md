# ILLUMINATI kernel driver

Optional memory driver for the external. Without it the overlay runs on `OpenProcess` +
`ReadProcessMemory`; with it every read and write goes through IOCTLs to `\\.\Illuminati`, and the
main module address comes from the kernel, so a client that refuses a process handle can still be
read.

This directory is the entire driver. It is **not** referenced by the overlay's CMake build and no
binary of it is shipped.

## Files

| File | What it is |
|---|---|
| `proto.h` | Kernel copy of the wire protocol. Struct layouts and CTL codes are asserted at compile time against the same numbers `src/kernel_proto.hpp` produces. |
| `driver.c` | The driver: device + symbolic link, four IOCTLs, validation, unload. |
| `IlluminatiDriver.vcxproj` | WDK project, `DriverType=WDM`, x64 Debug/Release. |
| `install.cmd` / `uninstall.cmd` | Legacy service create/start and stop/delete. |

## Protocol

All IOCTLs are `METHOD_BUFFERED`, `FILE_ANY_ACCESS`, `FILE_DEVICE_UNKNOWN`:

| IOCTL | Code | In | Out |
|---|---|---|---|
| ping | `0x222000` | `PingRequest` (8 B) | `PingReply` (16 B) |
| read | `0x222004` | `ReadRequest` (24 B) | exactly `size` target bytes |
| write | `0x222008` | `WriteRequest` (24 B) + payload | `WriteReply` (16 B) |
| base | `0x22200C` | `BaseRequest` (8 B) | `BaseReply` (24 B) |

`kMaxTransfer` is 64 KB. The overlay splits anything larger and never asks for more.

## Building

Requirements: Visual Studio 2022 with the "Desktop development with C++" workload, plus the
**Windows Driver Kit** (Visual Studio extension "Windows Driver Kit" or the standalone WDK). If
`C:\Program Files (x86)\Windows Kits\10\Include\<version>\km` is missing, the WDK is not installed
and nothing here will compile.

From a VS Developer Command Prompt:

```
msbuild driver\IlluminatiDriver.vcxproj /p:Configuration=Release /p:Platform=x64
```

Output: `driver\x64\Release\Illuminati.sys` (plus `.pdb`).

Two known non-blocking warnings you may see: `ExAllocatePoolWithTag` deprecation (silenced in
`driver.c` on purpose, the replacement `ExAllocatePool2` needs WDK 10.0.19041+) and
`DriverEntry`'s `PAGED_CODE` on some toolchains.

## Loading it

A WDM driver with no INF is a legacy service:

1. Enable test signing once, then reboot:

   ```
   bcdedit /set testsigning on
   ```

   This is required because the .sys is not signed by a certificate this machine trusts. Cross
   signing with a public CA is not available for new kernel drivers, so test-signing mode is the
   practical route on a machine you control.

2. Sign it with a locally trusted test certificate (create one with the WDK's `MakeCert` /
   `New-SelfSignedCertificate` + `signtool`):

   ```
   signtool sign /fd sha256 /a /f testcert.pfx /p <password> driver\x64\Release\Illuminati.sys
   ```

3. Copy `Illuminati.sys` next to `install.cmd` and run `install.cmd` from an elevated prompt.

4. Start the loader. The kernel mode card should read `kernel driver v1 ready`; if it says "not
   loaded", the service is not running; if it says "access denied", the loader is not elevated
   (the device is opened with the default device ACL, which grants SYSTEM and Administrators).

Verify by hand at any time:

```
sc query Illuminati
```

## What the overlay does with it

* `KernelMemory::Open()` pings the device and refuses it unless the reply magic, protocol version
  and read+write capabilities all match.
* `KernelMemory::QueryBase()` calls the base IOCTL. If the driver did not advertise `kCapBase`,
  the overlay keeps using the handle to find the module and says so in the loader and the STATUS
  panel.
* With base available and no process handle, `Target` resolves the module through the driver and
  the whole chain runs handle-free.

## Limits, stated plainly

* The driver copies between the caller's context and the target with `MmCopyVirtualMemory`. A
  protected process that blocks this (PPL, or a driver above this one filtering the calls) will
  return `STATUS_ACCESS_DENIED` per call; nothing here defeats that.
* Protection against the client detecting external modification is not a driver feature. Writing
  fewer fields, into objects re-confirmed live, is what the overlay does; a kernel driver changes
  how the write is delivered, not whether the target notices it.
* 32-bit and 64-bit targets are both handled for the base query; the overlay itself is x64 only.
