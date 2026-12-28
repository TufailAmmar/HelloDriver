#include <ntddk.h>

// Registry filter callback registration handle
static PVOID g_RegistryCookie = NULL;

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
        g_RegistryCookie = NULL;
    }

    return status;
}

VOID UnregisterRegistryFilter()
{
    if (g_RegistryCookie) {
        CmUnRegisterCallback(g_RegistryCookie);
        g_RegistryCookie = NULL;
    }
}
