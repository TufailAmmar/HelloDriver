#include <ntddk.h>
#include "ProfileLayout.h"

#define DEVICE_NAME      L"\\Device\\HelloDriver"
#define SYMBOLIC_NAME    L"\\DosDevices\\HelloDriver"
#define IOCTL_HELLO_SET_DISK_INFO CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)

// Global 32 KB (0x8000) profile storage
PUCHAR g_ProfileBuffer = NULL;

// Declarations from Module 1 (Registry Filter)
extern NTSTATUS RegisterRegistryFilter(PDRIVER_OBJECT DriverObject);
extern VOID UnregisterRegistryFilter();

// Handles CreateFile and CloseHandle from your user-mode client
NTSTATUS DispatchCreateClose(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

// Handles DeviceIoControl (loads your 0x8000 profile into g_ProfileBuffer)
NTSTATUS DispatchDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    UNREFERENCED_PARAMETER(DeviceObject);

    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (irpSp->Parameters.DeviceIoControl.IoControlCode == IOCTL_HELLO_SET_DISK_INFO) {
        ULONG inputLen = irpSp->Parameters.DeviceIoControl.InputBufferLength;

        if (inputLen == PROFILE_TOTAL_SIZE && Irp->AssociatedIrp.SystemBuffer != NULL) {
            // Allocate 0x8000 bytes on first load
            if (!g_ProfileBuffer) {
                g_ProfileBuffer = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, PROFILE_TOTAL_SIZE, 'FORP');
            }

            if (g_ProfileBuffer) {
                RtlCopyMemory(g_ProfileBuffer, Irp->AssociatedIrp.SystemBuffer, PROFILE_TOTAL_SIZE);
                status = STATUS_SUCCESS;
                info = PROFILE_TOTAL_SIZE;
                DbgPrint("[HelloDriver] Loaded 0x8000 profile successfully.\n");
            } else {
                status = STATUS_INSUFFICIENT_RESOURCES;
            }
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
    }

    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

// Runs when you stop/unload the driver (sc stop)
VOID DriverUnload(PDRIVER_OBJECT DriverObject) {
    UNICODE_STRING symLink = RTL_CONSTANT_STRING(SYMBOLIC_NAME);

    // 1. Unregister registry callback first so no callbacks run while freeing memory
    UnregisterRegistryFilter();

    // 2. Free the 32 KB profile buffer
    if (g_ProfileBuffer) {
        ExFreePoolWithTag(g_ProfileBuffer, 'FORP');
        g_ProfileBuffer = NULL;
    }

    // 3. Delete symbolic link and device object
    IoDeleteSymbolicLink(&symLink);
    if (DriverObject->DeviceObject) {
        IoDeleteDevice(DriverObject->DeviceObject);
    }

    DbgPrint("[HelloDriver] Driver unloaded.\n");
}

// Main kernel entry point (equivalent to main() in user mode)
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);

    NTSTATUS status;
    PDEVICE_OBJECT deviceObject = NULL;
    UNICODE_STRING devName = RTL_CONSTANT_STRING(DEVICE_NAME);
    UNICODE_STRING symLink = RTL_CONSTANT_STRING(SYMBOLIC_NAME);

    // 1. Create the device object so user-mode apps can open \\.\HelloDriver
    status = IoCreateDevice(
        DriverObject,
        0,
        &devName,
        FILE_DEVICE_UNKNOWN,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &deviceObject
    );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    // 2. Create the Win32 symbolic link (\\.\HelloDriver)
    status = IoCreateSymbolicLink(&symLink, &devName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(deviceObject);
        return status;
    }

    // 3. Register IRP Major Function dispatch routines
    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchDeviceControl;
    DriverObject->DriverUnload                         = DriverUnload;

    // 4. Register Module 1 (Registry Filter)
    status = RegisterRegistryFilter(DriverObject);
    if (!NT_SUCCESS(status)) {
        IoDeleteSymbolicLink(&symLink);
        IoDeleteDevice(deviceObject);
        return status;
    }

    DbgPrint("[HelloDriver] DriverEntry initialized successfully.\n");
    return STATUS_SUCCESS;
}
