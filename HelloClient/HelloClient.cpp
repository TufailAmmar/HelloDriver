#include <windows.h>
#include <winioctl.h>
#include <iostream>
#include "Shared.h"

void PrintPhysicalDrive0Info()
{
    HANDLE hDisk = CreateFileW(
        L"\\\\.\\PhysicalDrive0",
        0,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        0,
        nullptr
    );

    if (hDisk == INVALID_HANDLE_VALUE)
        return;

    STORAGE_PROPERTY_QUERY query = {};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;

    BYTE buffer[1024] = { 0 };
    DWORD bytesReturned = 0;

    if (DeviceIoControl(hDisk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), buffer, sizeof(buffer), &bytesReturned, nullptr))
    {
        auto* desc = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buffer);
        const char* model = (desc->ProductIdOffset != 0) ? reinterpret_cast<const char*>(buffer + desc->ProductIdOffset) : "(none)";
        const char* serial = (desc->SerialNumberOffset != 0) ? reinterpret_cast<const char*>(buffer + desc->SerialNumberOffset) : "(none)";

        std::cout << "PhysicalDrive0 Model : [" << model << "]\n"
            << "PhysicalDrive0 Serial: [" << serial << "]\n";
    }

    CloseHandle(hDisk);
}

int main()
{
    // 1. Open Control Device and send new Model & Serial strings
    HANDLE hCtrl = CreateFileW(
        L"\\\\.\\HelloDriver",
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );

    if (hCtrl == INVALID_HANDLE_VALUE)
    {
        std::cerr << "Failed to open HelloDriver control device. Error: " << GetLastError() << "\n";
        return 1;
    }

    DISK_SPOOF_CONFIG config = {};
    strcpy_s(config.NewModel, "NVME-PRO-2TB");
    strcpy_s(config.NewSerial, "WIN2026X");

    DWORD bytesReturned = 0;
    if (DeviceIoControl(hCtrl, IOCTL_HELLO_SET_DISK_INFO, &config, sizeof(config), nullptr, 0, &bytesReturned, nullptr))
    {
        std::cout << "Successfully updated driver strings in RAM!\n\n";
    }
    CloseHandle(hCtrl);

    // 2. Query PhysicalDrive0 directly to verify both Model and Serial changed
    PrintPhysicalDrive0Info();
    return 0;
}
