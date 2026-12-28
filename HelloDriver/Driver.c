#include <ntddk.h>
#include <ntddstor.h>
#include <ntdddisk.h>
#include <ntddscsi.h>
#include "Shared.h"

#define CONTROL_DEVICE_NAME   L"\\Device\\HelloDriver"
#define CONTROL_SYMBOLIC_LINK L"\\DosDevices\\HelloDriver"
#define ATA_IDENTIFY_DEVICE   0xEC
#define SCSIOP_INQUIRY_CMD    0x12

typedef struct _COMMON_DEVICE_EXTENSION {
    BOOLEAN IsFilter;
} COMMON_DEVICE_EXTENSION, * PCOMMON_DEVICE_EXTENSION;

typedef struct _FILTER_DEVICE_EXTENSION {
    BOOLEAN IsFilter;
    PDEVICE_OBJECT LowerDeviceObject;
    IO_REMOVE_LOCK RemoveLock;
} FILTER_DEVICE_EXTENSION, * PFILTER_DEVICE_EXTENSION;

typedef struct _IRP_CONTEXT {
    ULONG IoControlCode;
    ULONG DataBufferOffset;
    ULONG DataTransferLength;
    PMDL  DirectMdl;          // MDL-locked buffer for IOCTL_SCSI_PASS_THROUGH_DIRECT
    UCHAR ScsiCdb1;
    UCHAR ScsiCdb2;
} IRP_CONTEXT, * PIRP_CONTEXT;

KSPIN_LOCK g_ConfigLock;
char g_SpoofModel[32] = "NVME-PRO-2TB";
char g_SpoofSerial[32] = "WIN2026X";
PDEVICE_OBJECT g_ControlDevice = NULL;
PDEVICE_OBJECT g_FilterDevice = NULL;
BOOLEAN g_ProcessNotifyRegistered = FALSE;

DRIVER_INITIALIZE DriverEntry;
DRIVER_UNLOAD DriverUnload;
DRIVER_DISPATCH DispatchPassThrough;
DRIVER_DISPATCH DispatchCreateClose;
DRIVER_DISPATCH DispatchDeviceControl;
IO_COMPLETION_ROUTINE StorageIoctlCompletion;

// ============================================================================
// 1. Real-Time Process Creation & Termination Callback
// ============================================================================
VOID OnProcessNotify(
    _Inout_ PEPROCESS Process,
    _In_ HANDLE ProcessId,
    _Inout_opt_ PPS_CREATE_NOTIFY_INFO CreateInfo)
{
    UNREFERENCED_PARAMETER(Process);

    if (CreateInfo != NULL)
    {
        KdPrint(("HelloDriver [PROC START]: PID=%lu | ParentPID=%lu | Image=%wZ\n",
            HandleToULong(ProcessId),
            HandleToULong(CreateInfo->ParentProcessId),
            CreateInfo->ImageFileName));
    }
    else
    {
        KdPrint(("HelloDriver [PROC EXIT] : PID=%lu\n", HandleToULong(ProcessId)));
    }
}

// ============================================================================
// 2. Helpers for Storage Descriptor, ATA Identify, and SCSI Inquiry Buffers
// ============================================================================
VOID CopyCurrentSpoofStrings(_Out_writes_(32) PCHAR OutModel, _Out_writes_(32) PCHAR OutSerial)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&g_ConfigLock, &oldIrql);
    RtlCopyMemory(OutModel, g_SpoofModel, 32);
    RtlCopyMemory(OutSerial, g_SpoofSerial, 32);
    KeReleaseSpinLock(&g_ConfigLock, oldIrql);
}

VOID OverwriteDescriptorString(
    _Inout_ PUCHAR BaseBuffer,
    _In_ ULONG_PTR TotalBytes,
    _In_ ULONG Offset,
    _In_ PCSZ NewString)
{
    if (Offset == 0 || Offset >= TotalBytes || NewString == NULL || NewString[0] == '\0')
        return;

    PCHAR targetStr = (PCHAR)(BaseBuffer + Offset);
    SIZE_T maxLen = TotalBytes - Offset;

    SIZE_T origLen = 0;
    while (origLen < maxLen && targetStr[origLen] != '\0')
    {
        origLen++;
    }

    if (origLen == 0)
        return;

    SIZE_T copyLen = min(origLen, strlen(NewString));
    RtlCopyMemory(targetStr, NewString, copyLen);
    for (SIZE_T i = copyLen; i < origLen; i++)
    {
        targetStr[i] = ' ';
    }
}

VOID WriteAtaByteSwappedString(
    _Out_writes_bytes_(FieldBytes) PUCHAR Dest,
    _In_ SIZE_T FieldBytes,
    _In_ PCSZ Source)
{
    CHAR temp[40] = { 0 };
    RtlFillMemory(temp, FieldBytes, ' ');

    SIZE_T srcLen = min(FieldBytes, strlen(Source));
    RtlCopyMemory(temp, Source, srcLen);

    for (SIZE_T i = 0; i + 1 < FieldBytes; i += 2)
    {
        Dest[i] = (UCHAR)temp[i + 1];
        Dest[i + 1] = (UCHAR)temp[i];
    }
}

VOID SpoofAtaIdentifySector(_Inout_updates_bytes_(512) PUCHAR Sector512)
{
    char localModel[32] = { 0 };
    char localSerial[32] = { 0 };
    CopyCurrentSpoofStrings(localModel, localSerial);

    // ATA IDENTIFY_DEVICE_DATA: Bytes 20..39 = Serial (20B), Bytes 54..93 = Model (40B)
    WriteAtaByteSwappedString(Sector512 + 20, 20, localSerial);
    WriteAtaByteSwappedString(Sector512 + 54, 40, localModel);
}

VOID SpoofScsiInquiryBuffer(
    _Inout_updates_bytes_(BufLen) PUCHAR DataBuf,
    _In_ ULONG BufLen,
    _In_ UCHAR Cdb1,
    _In_ UCHAR Cdb2)
{
    if (DataBuf == NULL || BufLen < 4)
        return;

    char localModel[32] = { 0 };
    char localSerial[32] = { 0 };
    CopyCurrentSpoofStrings(localModel, localSerial);

    BOOLEAN evpd = (Cdb1 & 0x01) != 0;

    if (!evpd && BufLen >= 32)
    {
        // Standard SCSI Inquiry: Bytes 16..31 (16 bytes) = Product ID (Model)
        RtlFillMemory(DataBuf + 16, 16, ' ');
        SIZE_T copyLen = min(16, strlen(localModel));
        if (copyLen > 0)
        {
            RtlCopyMemory(DataBuf + 16, localModel, copyLen);
        }
        KdPrint(("HelloDriver: Spoofed SCSI Standard Inquiry Model!\n"));
    }
    else if (evpd && Cdb2 == 0x80 && BufLen > 4)
    {
        // VPD Page 0x80 (Unit Serial Number): Byte 3 = PageLength, Bytes 4.. = Serial
        UCHAR pageLen = DataBuf[3];
        if (pageLen > 0 && (ULONG)(4 + pageLen) <= BufLen)
        {
            RtlFillMemory(DataBuf + 4, pageLen, ' ');
            SIZE_T copyLen = min((SIZE_T)pageLen, strlen(localSerial));
            if (copyLen > 0)
            {
                RtlCopyMemory(DataBuf + 4, localSerial, copyLen);
            }
            KdPrint(("HelloDriver: Spoofed SCSI VPD 0x80 Serial!\n"));
        }
    }
}

// ============================================================================
// 3. Completion Routine (DISPATCH_LEVEL Safe)
// ============================================================================
NTSTATUS StorageIoctlCompletion(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_reads_opt_(_Inexpressible_("varies")) PVOID Context)
{
    PFILTER_DEVICE_EXTENSION ext = (PFILTER_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PIRP_CONTEXT ctx = (PIRP_CONTEXT)Context;

    if (Irp->PendingReturned)
    {
        IoMarkIrpPending(Irp);
    }

    if (ctx != NULL)
    {
        if (NT_SUCCESS(Irp->IoStatus.Status))
        {
            PUCHAR baseBuf = (PUCHAR)Irp->AssociatedIrp.SystemBuffer;
            ULONG_PTR totalBytes = Irp->IoStatus.Information;

            if (ctx->IoControlCode == IOCTL_STORAGE_QUERY_PROPERTY &&
                baseBuf != NULL &&
                totalBytes >= sizeof(STORAGE_DEVICE_DESCRIPTOR))
            {
                char localModel[32] = { 0 };
                char localSerial[32] = { 0 };
                CopyCurrentSpoofStrings(localModel, localSerial);

                PSTORAGE_DEVICE_DESCRIPTOR desc = (PSTORAGE_DEVICE_DESCRIPTOR)baseBuf;
                OverwriteDescriptorString(baseBuf, totalBytes, desc->ProductIdOffset, localModel);
                OverwriteDescriptorString(baseBuf, totalBytes, desc->SerialNumberOffset, localSerial);
            }
            else if (ctx->IoControlCode == SMART_RCV_DRIVE_DATA && baseBuf != NULL)
            {
                ULONG headerSize = FIELD_OFFSET(SENDCMDOUTPARAMS, bBuffer);
                if (totalBytes >= headerSize + 512)
                {
                    PSENDCMDOUTPARAMS outParams = (PSENDCMDOUTPARAMS)baseBuf;
                    SpoofAtaIdentifySector(outParams->bBuffer);
                    KdPrint(("HelloDriver: Spoofed SMART_RCV_DRIVE_DATA Identify sector!\n"));
                }
            }
            else if (ctx->IoControlCode == IOCTL_ATA_PASS_THROUGH && baseBuf != NULL)
            {
                if (ctx->DataBufferOffset > 0 && totalBytes >= (ULONG_PTR)ctx->DataBufferOffset + 512)
                {
                    SpoofAtaIdentifySector(baseBuf + ctx->DataBufferOffset);
                    KdPrint(("HelloDriver: Spoofed IOCTL_ATA_PASS_THROUGH Identify sector!\n"));
                }
            }
            else if (ctx->IoControlCode == IOCTL_SCSI_PASS_THROUGH && baseBuf != NULL)
            {
                if (ctx->DataBufferOffset > 0 &&
                    ctx->DataTransferLength > 0 &&
                    totalBytes >= (ULONG_PTR)ctx->DataBufferOffset + ctx->DataTransferLength)
                {
                    SpoofScsiInquiryBuffer(
                        baseBuf + ctx->DataBufferOffset,
                        ctx->DataTransferLength,
                        ctx->ScsiCdb1,
                        ctx->ScsiCdb2);
                }
            }
            else if (ctx->IoControlCode == IOCTL_SCSI_PASS_THROUGH_DIRECT && ctx->DirectMdl != NULL)
            {
                PUCHAR mappedBuf = (PUCHAR)MmGetSystemAddressForMdlSafe(ctx->DirectMdl, NormalPagePriority);
                if (mappedBuf != NULL && ctx->DataTransferLength > 0)
                {
                    SpoofScsiInquiryBuffer(
                        mappedBuf,
                        ctx->DataTransferLength,
                        ctx->ScsiCdb1,
                        ctx->ScsiCdb2);
                }
            }
        }

        // Always unlock and free the MDL if we allocated one for SCSI_PASS_THROUGH_DIRECT
        if (ctx->DirectMdl != NULL)
        {
            MmUnlockPages(ctx->DirectMdl);
            IoFreeMdl(ctx->DirectMdl);
            ctx->DirectMdl = NULL;
        }

        ExFreePoolWithTag(ctx, 'xtcH');
    }

    IoReleaseRemoveLock(&ext->RemoveLock, Irp);
    return STATUS_CONTINUE_COMPLETION;
}

// ============================================================================
// 4. IRP Dispatch Routines
// ============================================================================
NTSTATUS DispatchCreateClose(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PCOMMON_DEVICE_EXTENSION common = (PCOMMON_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    if (!common->IsFilter)
    {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
    return DispatchPassThrough(DeviceObject, Irp);
}
NTSTATUS DispatchPassThrough(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PCOMMON_DEVICE_EXTENSION common = (PCOMMON_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    if (!common->IsFilter)
    {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    PFILTER_DEVICE_EXTENSION ext = (PFILTER_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    NTSTATUS status = IoAcquireRemoveLock(&ext->RemoveLock, Irp);
    if (!NT_SUCCESS(status))
    {
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    status = IoCallDriver(ext->LowerDeviceObject, Irp);
    IoReleaseRemoveLock(&ext->RemoveLock, Irp);
    return status;
}
NTSTATUS DispatchDeviceControl(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PCOMMON_DEVICE_EXTENSION common = (PCOMMON_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG ioctlCode = stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG inputLen = stack->Parameters.DeviceIoControl.InputBufferLength;
    // --- BRANCH A: Control Device (\Device\HelloDriver) ---
    if (!common->IsFilter)
    {
        NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
        if (ioctlCode == IOCTL_HELLO_SET_DISK_INFO)
        {
            if (Irp->AssociatedIrp.SystemBuffer != NULL && inputLen >= sizeof(DISK_SPOOF_CONFIG))
            {
                PDISK_SPOOF_CONFIG cfg = (PDISK_SPOOF_CONFIG)Irp->AssociatedIrp.SystemBuffer;
                KIRQL oldIrql;
                KeAcquireSpinLock(&g_ConfigLock, &oldIrql);
                RtlCopyMemory(g_SpoofModel, cfg->NewModel, sizeof(g_SpoofModel));
                g_SpoofModel[sizeof(g_SpoofModel) - 1] = '\0';
                RtlCopyMemory(g_SpoofSerial, cfg->NewSerial, sizeof(g_SpoofSerial));
                g_SpoofSerial[sizeof(g_SpoofSerial) - 1] = '\0';
                KeReleaseSpinLock(&g_ConfigLock, oldIrql);
                KdPrint(("HelloDriver: Updated Model='%s', Serial='%s'\n", g_SpoofModel, g_SpoofSerial));
                status = STATUS_SUCCESS;
            }
            else
            {
                status = STATUS_BUFFER_TOO_SMALL;
            }
        }
        Irp->IoStatus.Status = status;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }
    // --- BRANCH B: Filter Device (Harddisk0) ---
    PFILTER_DEVICE_EXTENSION ext = (PFILTER_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    NTSTATUS status = IoAcquireRemoveLock(&ext->RemoveLock, Irp);
    if (!NT_SUCCESS(status))
    {
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }
    BOOLEAN shouldIntercept = FALSE;
    ULONG dataOffset = 0;
    ULONG transferLen = 0;
    PVOID directUserBuf = NULL;
    UCHAR cdb1 = 0, cdb2 = 0;
    if (Irp->AssociatedIrp.SystemBuffer != NULL)
    {
        if (ioctlCode == IOCTL_STORAGE_QUERY_PROPERTY && inputLen >= sizeof(STORAGE_PROPERTY_QUERY))
        {
            PSTORAGE_PROPERTY_QUERY query = (PSTORAGE_PROPERTY_QUERY)Irp->AssociatedIrp.SystemBuffer;
            if (query->PropertyId == StorageDeviceProperty && query->QueryType == PropertyStandardQuery)
            {
                shouldIntercept = TRUE;
            }
        }
        else if (ioctlCode == SMART_RCV_DRIVE_DATA && inputLen >= sizeof(SENDCMDINPARAMS))
        {
            PSENDCMDINPARAMS inParams = (PSENDCMDINPARAMS)Irp->AssociatedIrp.SystemBuffer;
            if (inParams->irDriveRegs.bCommandReg == ATA_IDENTIFY_DEVICE)
            {
                shouldIntercept = TRUE;
            }
        }
        else if (ioctlCode == IOCTL_ATA_PASS_THROUGH && inputLen >= sizeof(ATA_PASS_THROUGH_EX))
        {
            PATA_PASS_THROUGH_EX ataEx = (PATA_PASS_THROUGH_EX)Irp->AssociatedIrp.SystemBuffer;
            if ((ataEx->AtaFlags & ATA_FLAGS_DATA_IN) &&
                ataEx->CurrentTaskFile[6] == ATA_IDENTIFY_DEVICE &&
                ataEx->DataTransferLength >= 512)
            {
                shouldIntercept = TRUE;
                dataOffset = (ULONG)ataEx->DataBufferOffset;
            }
        }
        else if (ioctlCode == IOCTL_SCSI_PASS_THROUGH && inputLen >= sizeof(SCSI_PASS_THROUGH))
        {
            PSCSI_PASS_THROUGH spt = (PSCSI_PASS_THROUGH)Irp->AssociatedIrp.SystemBuffer;
            if (spt->DataIn == SCSI_IOCTL_DATA_IN &&
                spt->CdbLength >= 6 &&
                spt->Cdb[0] == SCSIOP_INQUIRY_CMD &&
                spt->DataTransferLength >= 4)
            {
                shouldIntercept = TRUE;
                dataOffset = (ULONG)spt->DataBufferOffset;
                transferLen = spt->DataTransferLength;
                cdb1 = spt->Cdb[1];
                cdb2 = spt->Cdb[2];
            }
        }
        else if (ioctlCode == IOCTL_SCSI_PASS_THROUGH_DIRECT && inputLen >= sizeof(SCSI_PASS_THROUGH_DIRECT))
        {
            PSCSI_PASS_THROUGH_DIRECT sptd = (PSCSI_PASS_THROUGH_DIRECT)Irp->AssociatedIrp.SystemBuffer;
            if (sptd->DataIn == SCSI_IOCTL_DATA_IN &&
                sptd->CdbLength >= 6 &&
                sptd->Cdb[0] == SCSIOP_INQUIRY_CMD &&
                sptd->DataTransferLength >= 4 &&
                sptd->DataBuffer != NULL)
            {
                shouldIntercept = TRUE;
                directUserBuf = sptd->DataBuffer;
                transferLen = sptd->DataTransferLength;
                cdb1 = sptd->Cdb[1];
                cdb2 = sptd->Cdb[2];
            }
        }
    }
    if (shouldIntercept)
    {
        PIRP_CONTEXT ctx = (PIRP_CONTEXT)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(IRP_CONTEXT), 'xtcH');
        if (ctx != NULL)
        {
            RtlZeroMemory(ctx, sizeof(IRP_CONTEXT));
            ctx->IoControlCode = ioctlCode;
            ctx->DataBufferOffset = dataOffset;
            ctx->DataTransferLength = transferLen;
            ctx->ScsiCdb1 = cdb1;
            ctx->ScsiCdb2 = cdb2;
            // Lock user buffer pages via MDL so StorageIoctlCompletion can safely write at DISPATCH_LEVEL
            if (ioctlCode == IOCTL_SCSI_PASS_THROUGH_DIRECT && directUserBuf != NULL)
            {
                PMDL mdl = IoAllocateMdl(directUserBuf, transferLen, FALSE, FALSE, NULL);
                if (mdl != NULL)
                {
                    __try
                    {
                        MmProbeAndLockPages(mdl, Irp->RequestorMode, IoWriteAccess);
                        ctx->DirectMdl = mdl;
                    }
                    __except (EXCEPTION_EXECUTE_HANDLER)
                    {
                        IoFreeMdl(mdl);
                        ctx->DirectMdl = NULL;
                    }
                }
            }
            IoCopyCurrentIrpStackLocationToNext(Irp);
            IoSetCompletionRoutine(Irp, StorageIoctlCompletion, ctx, TRUE, TRUE, TRUE);
            return IoCallDriver(ext->LowerDeviceObject, Irp);
        }
    }
    IoSkipCurrentIrpStackLocation(Irp);
    status = IoCallDriver(ext->LowerDeviceObject, Irp);
    IoReleaseRemoveLock(&ext->RemoveLock, Irp);
    return status;
}
// ============================================================================
// 5. DriverUnload & DriverEntry
// ============================================================================
VOID DriverUnload(_In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
    if (g_ProcessNotifyRegistered)
    {
        PsSetCreateProcessNotifyRoutineEx(OnProcessNotify, TRUE);
        g_ProcessNotifyRegistered = FALSE;
    }
    if (g_ControlDevice != NULL)
    {
        UNICODE_STRING symLink = RTL_CONSTANT_STRING(CONTROL_SYMBOLIC_LINK);
        IoDeleteSymbolicLink(&symLink);
        IoDeleteDevice(g_ControlDevice);
        g_ControlDevice = NULL;
    }
    if (g_FilterDevice != NULL)
    {
        PFILTER_DEVICE_EXTENSION ext = (PFILTER_DEVICE_EXTENSION)g_FilterDevice->DeviceExtension;
        if (ext->LowerDeviceObject != NULL)
        {
            IoDetachDevice(ext->LowerDeviceObject);
        }
        IoReleaseRemoveLockAndWait(&ext->RemoveLock, DriverObject);
        IoDeleteDevice(g_FilterDevice);
        g_FilterDevice = NULL;
    }
    KdPrint(("HelloDriver: Unloaded all callbacks, control device, and disk filter!\n"));
}
NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);
    KeInitializeSpinLock(&g_ConfigLock);
    for (ULONG i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
    {
        DriverObject->MajorFunction[i] = DispatchPassThrough;
    }
    DriverObject->MajorFunction[IRP_MJ_CREATE] = DispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = DispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchDeviceControl;
    DriverObject->DriverUnload = DriverUnload;
    // 1. Create Control Device (\Device\HelloDriver)
    UNICODE_STRING ctrlName = RTL_CONSTANT_STRING(CONTROL_DEVICE_NAME);
    UNICODE_STRING symLink = RTL_CONSTANT_STRING(CONTROL_SYMBOLIC_LINK);
    NTSTATUS status = IoCreateDevice(
        DriverObject,
        sizeof(COMMON_DEVICE_EXTENSION),
        &ctrlName,
        FILE_DEVICE_UNKNOWN,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &g_ControlDevice
    );
    if (!NT_SUCCESS(status))
        return status;
    ((PCOMMON_DEVICE_EXTENSION)g_ControlDevice->DeviceExtension)->IsFilter = FALSE;
    g_ControlDevice->Flags |= DO_BUFFERED_IO;
    status = IoCreateSymbolicLink(&symLink, &ctrlName);
    if (!NT_SUCCESS(status))
    {
        IoDeleteDevice(g_ControlDevice);
        return status;
    }
    g_ControlDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    // 2. Attach Filter Device to \Device\Harddisk0\DR0
    UNICODE_STRING targetName = RTL_CONSTANT_STRING(L"\\Device\\Harddisk0\\DR0");
    PFILE_OBJECT fileObject = NULL;
    PDEVICE_OBJECT targetDevice = NULL;
    status = IoGetDeviceObjectPointer(&targetName, FILE_READ_ATTRIBUTES, &fileObject, &targetDevice);
    if (!NT_SUCCESS(status))
    {
        IoDeleteSymbolicLink(&symLink);
        IoDeleteDevice(g_ControlDevice);
        return status;
    }
    status = IoCreateDevice(
        DriverObject,
        sizeof(FILTER_DEVICE_EXTENSION),
        NULL,
        targetDevice->DeviceType,
        0,
        FALSE,
        &g_FilterDevice
    );
    if (!NT_SUCCESS(status))
    {
        ObDereferenceObject(fileObject);
        IoDeleteSymbolicLink(&symLink);
        IoDeleteDevice(g_ControlDevice);
        return status;
    }
    PFILTER_DEVICE_EXTENSION ext = (PFILTER_DEVICE_EXTENSION)g_FilterDevice->DeviceExtension;
    RtlZeroMemory(ext, sizeof(FILTER_DEVICE_EXTENSION));
    ext->IsFilter = TRUE;
    IoInitializeRemoveLock(&ext->RemoveLock, 'tlfH', 0, 0);
    IoAcquireRemoveLock(&ext->RemoveLock, DriverObject);
    g_FilterDevice->Flags |= (targetDevice->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE));
    ext->LowerDeviceObject = IoAttachDeviceToDeviceStack(g_FilterDevice, targetDevice);
    ObDereferenceObject(fileObject);
    if (ext->LowerDeviceObject == NULL)
    {
        IoDeleteDevice(g_FilterDevice);
        IoDeleteSymbolicLink(&symLink);
        IoDeleteDevice(g_ControlDevice);
        return STATUS_NO_SUCH_DEVICE;
    }
    g_FilterDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    // 3. Register Real-Time Process Notification Callback
    status = PsSetCreateProcessNotifyRoutineEx(OnProcessNotify, FALSE);
    if (NT_SUCCESS(status))
    {
        g_ProcessNotifyRegistered = TRUE;
        KdPrint(("HelloDriver: Process notify callback registered!\n"));
    }
    else
    {
        KdPrint(("HelloDriver: PsSetCreateProcessNotifyRoutineEx failed (0x%08X)\n", status));
    }
    KdPrint(("HelloDriver: Full driver active!\n"));
    return STATUS_SUCCESS;
}