#pragma once
#pragma once

#define IOCTL_HELLO_SET_DISK_INFO CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _DISK_SPOOF_CONFIG {
    char NewModel[32];
    char NewSerial[32];
} DISK_SPOOF_CONFIG, * PDISK_SPOOF_CONFIG;

