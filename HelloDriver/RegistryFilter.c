#include <ntddk.h>

// Registry filter callback registration cookie
static LARGE_INTEGER g_RegistryCookie = { 0 };

// Registry notification callback
NTSTATUS RegistryCallback(
    PVOID CallbackContext,
    PVOID Argument1,
    PVOID Argument2
)
{
    UNREFERENCED_PARAMETER(CallbackContext);
    UNREFERENCED_PARAMETER(Argument1);
    UNREFERENCED_PARAMETER(Argument2);
    return STATUS_SUCCESS;
}

NTSTATUS RegisterRegistryFilter(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);

    NTSTATUS status = CmRegisterCallback(
        RegistryCallback,
        NULL,
        &g_RegistryCookie
    );

    if (!NT_SUCCESS(status)) {
        g_RegistryCookie.QuadPart = 0;
    }

    return status;
}

VOID UnregisterRegistryFilter()
{
    if (g_RegistryCookie.QuadPart != 0) {
        CmUnRegisterCallback(g_RegistryCookie);
        g_RegistryCookie.QuadPart = 0;
    }
}
