// ILLUMINATI kernel memory driver (WDM, non-PnP).
//
// Device:  \Device\Illuminati, user-mode path \\.\Illuminati.
// IOCTLs:  ping / read / write / base, all METHOD_BUFFERED, layout in proto.h.
//
// What it is for: the overlay runs with a process handle in user mode. When the client refuses
// that handle, this driver is the only remaining way to read and write its memory, so it also has
// to answer "where is the main module" - otherwise the overlay still needs EnumProcessModules,
// which needs the handle it was denied.
//
// Access model: the device object is created with an explicit security descriptor by the inf-free
// install path (see README). Everything else is checked per request: pid, canonical user address,
// transfer size ceiling, and that the address range does not wrap.
//
// Every byte copied crosses MmCopyVirtualMemory with PreviousMode = KernelMode, so bad pages come
// back as NTSTATUS rather than as an exception in an arbitrary caller context.

#include <ntifs.h>
#include <ntimage.h>

#include "proto.h"

#pragma warning(disable : 4996)  // ExAllocatePoolWithTag, kept for toolchains older than 10.0.19041

#define ILL_POOL_TAG 'DLLI'  // 'ILLD'

// Declared by ntoskrnl; declared here because ntifs.h does not always expose it.
NTKERNELAPI PVOID NTAPI PsGetProcessSectionBaseAddress(_In_ PEPROCESS Process);

// ---------------------------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------------------------

static BOOLEAN IllumiValidUserRange(ULONGLONG address, ULONG size)
{
    if (size == 0) {
        return FALSE;
    }
    if (address < ILL_MIN_USER_ADDRESS || address > ILL_MAX_USER_ADDRESS) {
        return FALSE;
    }
    // address + size - 1 must stay inside the user half; written this way so it cannot overflow.
    if ((ULONGLONG)size - 1ull > ILL_MAX_USER_ADDRESS - address) {
        return FALSE;
    }
    return TRUE;
}

static NTSTATUS IllumiCopy(PEPROCESS source, PVOID sourceAddress, PEPROCESS target,
                           PVOID targetAddress, SIZE_T size)
{
    SIZE_T copied = 0;
    NTSTATUS status = MmCopyVirtualMemory(source, sourceAddress, target, targetAddress, size,
                                          KernelMode, &copied);
    if (NT_SUCCESS(status) && copied != size) {
        status = STATUS_PARTIAL_COPY;
    }
    return status;
}

static VOID IllumiComplete(PIRP Irp, NTSTATUS status, ULONG_PTR information)
{
    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

// ---------------------------------------------------------------------------------------------
// ping: proves the device is this driver and advertises what it can do
// ---------------------------------------------------------------------------------------------

static NTSTATUS IllumiPing(PIRP Irp, PIO_STACK_LOCATION stack, PVOID buffer)
{
    const ULONG inLength = stack->Parameters.DeviceIoControl.InputBufferLength;
    const ULONG outLength = stack->Parameters.DeviceIoControl.OutputBufferLength;

    if (buffer == NULL || inLength < sizeof(ILL_PING_REQUEST) ||
        outLength < sizeof(ILL_PING_REPLY)) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    const ILL_PING_REQUEST request = *(const ILL_PING_REQUEST*)buffer;
    if (request.magic != ILL_REQUEST_MAGIC) {
        return STATUS_INVALID_PARAMETER;
    }
    if (request.version != ILL_PROTOCOL_VERSION) {
        return STATUS_REVISION_MISMATCH;
    }

    ILL_PING_REPLY* reply = (ILL_PING_REPLY*)buffer;
    reply->magic = ILL_REPLY_MAGIC;
    reply->version = ILL_PROTOCOL_VERSION;
    reply->capabilities = ILL_CAPABILITIES;
    reply->reserved = 0;

    IllumiComplete(Irp, STATUS_SUCCESS, sizeof(ILL_PING_REPLY));
    return STATUS_SUCCESS;
}

// ---------------------------------------------------------------------------------------------
// read: target memory -> the caller's system buffer
// ---------------------------------------------------------------------------------------------

static NTSTATUS IllumiRead(PIRP Irp, PIO_STACK_LOCATION stack, PVOID buffer)
{
    const ULONG inLength = stack->Parameters.DeviceIoControl.InputBufferLength;
    const ULONG outLength = stack->Parameters.DeviceIoControl.OutputBufferLength;

    if (buffer == NULL || inLength < sizeof(ILL_READ_REQUEST)) {
        return STATUS_INVALID_PARAMETER;
    }

    // Copied out first: the reply overwrites the request in the shared system buffer.
    const ILL_READ_REQUEST request = *(const ILL_READ_REQUEST*)buffer;
    if (request.magic != ILL_REQUEST_MAGIC) {
        return STATUS_INVALID_PARAMETER;
    }
    if (request.pid == 0 || request.pid == 4) {
        return STATUS_INVALID_PARAMETER;
    }
    if (request.size == 0 || request.size > ILL_MAX_TRANSFER) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!IllumiValidUserRange(request.address, request.size)) {
        return STATUS_INVALID_PARAMETER;
    }
    if (outLength < request.size) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    PEPROCESS target = NULL;
    NTSTATUS status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)request.pid, &target);
    if (!NT_SUCCESS(status)) {
        return STATUS_INVALID_CID;  // exited, or never existed
    }

    PVOID scratch = ExAllocatePoolWithTag(NonPagedPool, request.size, ILL_POOL_TAG);
    if (scratch == NULL) {
        ObDereferenceObject(target);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = IllumiCopy(target, (PVOID)(ULONG_PTR)request.address, PsGetCurrentProcess(), scratch,
                        request.size);
    if (NT_SUCCESS(status)) {
        RtlCopyMemory(buffer, scratch, request.size);
    }

    ExFreePoolWithTag(scratch, ILL_POOL_TAG);
    ObDereferenceObject(target);

    if (!NT_SUCCESS(status)) {
        return status;
    }
    IllumiComplete(Irp, STATUS_SUCCESS, request.size);
    return STATUS_SUCCESS;
}

// ---------------------------------------------------------------------------------------------
// write: request payload -> target memory
// ---------------------------------------------------------------------------------------------

static NTSTATUS IllumiWrite(PIRP Irp, PIO_STACK_LOCATION stack, PVOID buffer)
{
    const ULONG inLength = stack->Parameters.DeviceIoControl.InputBufferLength;

    if (buffer == NULL || inLength < sizeof(ILL_WRITE_REQUEST)) {
        return STATUS_INVALID_PARAMETER;
    }

    const ILL_WRITE_REQUEST request = *(const ILL_WRITE_REQUEST*)buffer;
    if (request.magic != ILL_REQUEST_MAGIC) {
        return STATUS_INVALID_PARAMETER;
    }
    if (request.pid == 0 || request.pid == 4) {
        return STATUS_INVALID_PARAMETER;
    }
    if (request.size == 0 || request.size > ILL_MAX_TRANSFER) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!IllumiValidUserRange(request.address, request.size)) {
        return STATUS_INVALID_PARAMETER;
    }
    // The payload follows the header inside the same input buffer; a short buffer means the caller
    // asked to write more than it sent, which is refused rather than zero-filled.
    if (inLength < sizeof(ILL_WRITE_REQUEST) + request.size) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    PEPROCESS target = NULL;
    NTSTATUS status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)request.pid, &target);
    if (!NT_SUCCESS(status)) {
        return STATUS_INVALID_CID;
    }

    PVOID scratch = ExAllocatePoolWithTag(NonPagedPool, request.size, ILL_POOL_TAG);
    if (scratch == NULL) {
        ObDereferenceObject(target);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlCopyMemory(scratch, (PUCHAR)buffer + sizeof(ILL_WRITE_REQUEST), request.size);
    status = IllumiCopy(PsGetCurrentProcess(), scratch, target,
                        (PVOID)(ULONG_PTR)request.address, request.size);

    ExFreePoolWithTag(scratch, ILL_POOL_TAG);
    ObDereferenceObject(target);

    if (!NT_SUCCESS(status)) {
        return status;
    }

    // Success reply occupies the head of the same buffer, which is at least 24 bytes long because
    // the input length was checked above.
    ILL_WRITE_REPLY* reply = (ILL_WRITE_REPLY*)buffer;
    reply->magic = ILL_REPLY_MAGIC;
    reply->status = ILL_WRITE_OK;
    reply->written = request.size;
    reply->reserved = 0;

    IllumiComplete(Irp, STATUS_SUCCESS, sizeof(ILL_WRITE_REPLY));
    return STATUS_SUCCESS;
}

// ---------------------------------------------------------------------------------------------
// base: main module address and SizeOfImage, read out of the target's PE header
// ---------------------------------------------------------------------------------------------

static NTSTATUS IllumiBase(PIRP Irp, PIO_STACK_LOCATION stack, PVOID buffer)
{
    const ULONG inLength = stack->Parameters.DeviceIoControl.InputBufferLength;
    const ULONG outLength = stack->Parameters.DeviceIoControl.OutputBufferLength;

    if (buffer == NULL || inLength < sizeof(ILL_BASE_REQUEST) ||
        outLength < sizeof(ILL_BASE_REPLY)) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    const ILL_BASE_REQUEST request = *(const ILL_BASE_REQUEST*)buffer;
    if (request.magic != ILL_REQUEST_MAGIC) {
        return STATUS_INVALID_PARAMETER;
    }
    if (request.pid == 0 || request.pid == 4) {
        return STATUS_INVALID_PARAMETER;
    }

    PEPROCESS target = NULL;
    NTSTATUS status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)request.pid, &target);
    if (!NT_SUCCESS(status)) {
        return STATUS_INVALID_CID;
    }

    const ULONGLONG base = (ULONGLONG)(ULONG_PTR)PsGetProcessSectionBaseAddress(target);
    if (base == 0 || base < ILL_MIN_USER_ADDRESS || base > ILL_MAX_USER_ADDRESS) {
        ObDereferenceObject(target);
        return STATUS_NOT_FOUND;
    }

    // DOS header, then the NT headers at e_lfanew. Both reads go through the same primitive every
    // other read uses, so a torn or unmapped image fails here instead of faulting.
    IMAGE_DOS_HEADER dos = {0};
    status = IllumiCopy(target, (PVOID)(ULONG_PTR)base, PsGetCurrentProcess(), &dos, sizeof(dos));
    if (!NT_SUCCESS(status) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        dos.e_lfanew > 0x4000) {
        ObDereferenceObject(target);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    const ULONGLONG ntAddress = base + (ULONG)dos.e_lfanew;
    if (!IllumiValidUserRange(ntAddress, sizeof(IMAGE_NT_HEADERS64))) {
        ObDereferenceObject(target);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    IMAGE_NT_HEADERS64 nt = {0};
    status = IllumiCopy(target, (PVOID)(ULONG_PTR)ntAddress, PsGetCurrentProcess(), &nt, sizeof(nt));
    if (!NT_SUCCESS(status) || nt.Signature != IMAGE_NT_SIGNATURE) {
        ObDereferenceObject(target);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    ULONG sizeOfImage = 0;
    if (nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        sizeOfImage = nt.OptionalHeader.SizeOfImage;
    } else {
        // 32-bit image: the same header read is long enough for IMAGE_NT_HEADERS32 to be valid,
        // because the 32-bit optional header is smaller.
        const IMAGE_NT_HEADERS32* nt32 = (const IMAGE_NT_HEADERS32*)&nt;
        if (nt32->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
            ObDereferenceObject(target);
            return STATUS_INVALID_IMAGE_FORMAT;
        }
        sizeOfImage = nt32->OptionalHeader.SizeOfImage;
    }

    ObDereferenceObject(target);

    if (sizeOfImage == 0 || sizeOfImage > 0x40000000ul) {
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    ILL_BASE_REPLY* reply = (ILL_BASE_REPLY*)buffer;
    reply->magic = ILL_REPLY_MAGIC;
    reply->status = ILL_BASE_OK;
    reply->base = base;
    reply->size = sizeOfImage;

    IllumiComplete(Irp, STATUS_SUCCESS, sizeof(ILL_BASE_REPLY));
    return STATUS_SUCCESS;
}

// ---------------------------------------------------------------------------------------------
// dispatch
// ---------------------------------------------------------------------------------------------

static NTSTATUS IllumiCreateClose(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    PAGED_CODE();
    IllumiComplete(Irp, STATUS_SUCCESS, 0);
    return STATUS_SUCCESS;
}

static NTSTATUS IllumiDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    PAGED_CODE();

    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    const ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    PVOID buffer = Irp->AssociatedIrp.SystemBuffer;

    NTSTATUS status;
    switch (code) {
        case ILL_CTL_PING:
            status = IllumiPing(Irp, stack, buffer);
            break;
        case ILL_CTL_READ:
            status = IllumiRead(Irp, stack, buffer);
            break;
        case ILL_CTL_WRITE:
            status = IllumiWrite(Irp, stack, buffer);
            break;
        case ILL_CTL_BASE:
            status = IllumiBase(Irp, stack, buffer);
            break;
        default:
            status = STATUS_INVALID_DEVICE_REQUEST;
            break;
    }

    // The three handlers that succeed complete the IRP themselves; anything that returns here
    // without having completed it failed, and gets completed with no data.
    if (status != STATUS_SUCCESS) {
        IllumiComplete(Irp, status, 0);
    }
    return status;
}

static VOID IllumiUnload(PDRIVER_OBJECT DriverObject)
{
    UNICODE_STRING symbolicLink;
    RtlInitUnicodeString(&symbolicLink, L"\\DosDevices\\Illuminati");
    IoDeleteSymbolicLink(&symbolicLink);

    if (DriverObject->DeviceObject != NULL) {
        IoDeleteDevice(DriverObject->DeviceObject);
    }
}

// ---------------------------------------------------------------------------------------------
// entry
// ---------------------------------------------------------------------------------------------

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);
    PAGED_CODE();

    UNICODE_STRING deviceName;
    RtlInitUnicodeString(&deviceName, L"\\Device\\Illuminati");

    PDEVICE_OBJECT device = NULL;
    // FILE_DEVICE_SECURE_OPEN makes the I/O manager apply the device security descriptor to every
    // open, not just the first one.
    NTSTATUS status =
        IoCreateDevice(DriverObject, 0, &deviceName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                       FALSE, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    UNICODE_STRING symbolicLink;
    RtlInitUnicodeString(&symbolicLink, L"\\DosDevices\\Illuminati");
    status = IoCreateSymbolicLink(&symbolicLink, &deviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(device);
        return status;
    }

    // The device is not buffered or direct by flag: for METHOD_BUFFERED the I/O manager hands us a
    // system buffer either way, and every IOCTL here is METHOD_BUFFERED.
    device->Flags &= ~DO_DEVICE_INITIALIZING;

    DriverObject->MajorFunction[IRP_MJ_CREATE] = IllumiCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = IllumiCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = IllumiCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = IllumiDeviceControl;
    DriverObject->DriverUnload = IllumiUnload;

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
               "Illuminati: driver loaded (protocol %lu, caps 0x%lx, max transfer %lu)\n",
               (ULONG)ILL_PROTOCOL_VERSION, (ULONG)ILL_CAPABILITIES, (ULONG)ILL_MAX_TRANSFER);
    return STATUS_SUCCESS;
}
