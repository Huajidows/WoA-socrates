#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <wchar.h>

NTSYSAPI NTSTATUS NTAPI NtUnloadDriver(PUNICODE_STRING);

int main(void)
{
    WCHAR path[512];
    DWORD bytes=sizeof(path);
    const WCHAR key[]=L"SYSTEM\\CurrentControlSet\\Services\\SocratesModemProbe";
    if (RegGetValueW(HKEY_LOCAL_MACHINE,key,L"ImagePath",RRF_RT_REG_SZ|RRF_RT_REG_EXPAND_SZ|RRF_NOEXPAND,
                     NULL,path,&bytes)!=ERROR_SUCCESS ||
        _wcsicmp(path,L"\\??\\C:\\Windows\\Temp\\SocratesProbe_233356E1_d18d2c\\SocratesModem.sys")!=0) {
        puts("Service image mismatch"); return 2;
    }
    UNICODE_STRING name;
    RtlInitUnicodeString(&name,L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\SocratesModemProbe");
    NTSTATUS status=NtUnloadDriver(&name);
    printf("NtUnloadDriver: 0x%08lx\n",(unsigned long)status);
    return status!=0;
}
