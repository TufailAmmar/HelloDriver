#pragma once
#include <ntddk.h>

#define PROFILE_TOTAL_SIZE   0x8000
#define PROFILE_MAGIC        0x55465852  // Example: 'RXFU' (adjust to match your writer)

// Exact payload offsets from your specification
#define OFF_MAGIC            0x0000  // uint32
#define OFF_VERSION_FLAG     0x0004  // uint32
#define OFF_SMBIOS_UUID      0x400C  // UTF-16LE
#define OFF_BOARD_SERIAL     0x420C  // UTF-16LE
#define OFF_BOARD_MANUF      0x440C  // UTF-16LE
#define OFF_BOARD_PRODUCT    0x460C  // UTF-16LE
#define OFF_SYSTEM_SERIAL    0x480C  // UTF-16LE
#define OFF_BIOS_VENDOR      0x4A0C  // UTF-16LE
#define OFF_BIOS_VERSION     0x4C0C  // UTF-16LE
#define OFF_CPU_ID           0x4E0C  // UTF-16LE
#define OFF_CPU_NAME         0x500C  // UTF-16LE
#define OFF_DISK_SERIAL      0x520C  // UTF-16LE
#define OFF_DISK_MODEL       0x540C  // UTF-16LE
#define OFF_SYS_MANUF        0x560C  // UTF-16LE
#define OFF_SYS_PRODUCT      0x580C  // UTF-16LE
#define OFF_VOLUME_SERIAL    0x5A0C  // uint32
#define OFF_MAC_ADDRESS      0x5A10  // byte[6]
#define OFF_MACHINE_GUID     0x5A18  // UTF-16LE
#define OFF_COMPUTER_NAME    0x5C18  // UTF-16LE
#define OFF_SECONDARY_ID     0x5C98  // UTF-16LE

extern PUCHAR g_ProfileBuffer;

// Helper to safely get a null-terminated UTF-16LE string pointer at an offset
__inline PCWSTR GetProfileString(ULONG Offset) {
    if (!g_ProfileBuffer || Offset >= PROFILE_TOTAL_SIZE) return NULL;
    PCWSTR str = (PCWSTR)(g_ProfileBuffer + Offset);
    return (str[0] != L'\0') ? str : NULL;
}
