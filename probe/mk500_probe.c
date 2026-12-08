#pragma warning(push)
#pragma warning(disable: 4115 4201 4214)
#include <windows.h>
#pragma warning(pop)

static HANDLE report_file = INVALID_HANDLE_VALUE;
static BOOL report_ok = TRUE;

static void WriteText(const WCHAR *text)
{
    char bytes[2048];
    DWORD written;
    int count = WideCharToMultiByte(CP_UTF8, 0, text, -1, bytes,
                                   sizeof(bytes), NULL, NULL);
    if (count <= 0 || !WriteFile(report_file, bytes, count - 1,
                                 &written, NULL) || written != (DWORD)(count - 1))
        report_ok = FALSE;
}

static void WriteNumber(const WCHAR *name, DWORD value)
{
    WCHAR line[256];
    wsprintfW(line, L"%s=%u (0x%08X)\r\n", name, value, value);
    WriteText(line);
}

static void ReadRegistryString(const WCHAR *path, const WCHAR *name)
{
    HKEY key;
    WCHAR value[256];
    WCHAR line[768];
    DWORD type = 0;
    DWORD size = sizeof(value) - sizeof(WCHAR);
    LONG result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key);
    if (result != ERROR_SUCCESS) {
        wsprintfW(line, L"HKLM\\%s\\%s: open failed %u\r\n", path, name, result);
        WriteText(line);
        return;
    }
    ZeroMemory(value, sizeof(value));
    result = RegQueryValueExW(key, name, NULL, &type, (BYTE *)value, &size);
    RegCloseKey(key);
    if (result == ERROR_SUCCESS && type == REG_SZ)
        wsprintfW(line, L"HKLM\\%s\\%s=%s\r\n", path, name, value);
    else
        wsprintfW(line, L"HKLM\\%s\\%s: query status %u, type %u\r\n",
                  path, name, result, type);
    WriteText(line);
}

static BOOL ReportPath(WCHAR *path)
{
    static const WCHAR filename[] = L"mk500-probe.txt";
    DWORD length = GetModuleFileNameW(NULL, path, MAX_PATH);
    DWORD directory = 0;
    DWORD i;
    if (!length || length >= MAX_PATH)
        return FALSE;
    for (i = 0; i < length; ++i)
        if (path[i] == L'\\')
            directory = i + 1;
    if (!directory || directory + sizeof(filename) / sizeof(WCHAR) > MAX_PATH)
        return FALSE;
    for (i = 0; i < sizeof(filename) / sizeof(WCHAR); ++i)
        path[directory + i] = filename[i];
    return TRUE;
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous,
                   LPWSTR command_line, int show)
{
    WCHAR path[MAX_PATH];
    WCHAR platform[256];
    WCHAR line[768];
    OSVERSIONINFOW version;
    SYSTEM_INFO system_info;
    MEMORYSTATUS memory;
    (void)instance;
    (void)previous;
    (void)command_line;
    (void)show;

    if (!ReportPath(path)) {
        MessageBoxW(NULL, L"Cannot determine the report path.", L"MK500 probe", MB_OK);
        return 1;
    }
    report_file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (report_file == INVALID_HANDLE_VALUE) {
        wsprintfW(line, L"Cannot write %s\r\nError %u", path, GetLastError());
        MessageBoxW(NULL, line, L"MK500 probe", MB_OK);
        return 1;
    }

    WriteText(L"MK500 / CERF diagnostic\r\n");
    WriteText(L"Memory values below are the running OS view, in bytes.\r\n");
    ZeroMemory(&version, sizeof(version));
    version.dwOSVersionInfoSize = sizeof(version);
    if (GetVersionExW(&version)) {
        wsprintfW(line, L"OS=%u.%u, build=%u, platform_id=%u\r\n",
                  version.dwMajorVersion, version.dwMinorVersion,
                  version.dwBuildNumber, version.dwPlatformId);
        WriteText(line);
    } else {
        WriteNumber(L"GetVersionExW_error", GetLastError());
    }
    ZeroMemory(platform, sizeof(platform));
    if (SystemParametersInfoW(SPI_GETPLATFORMTYPE,
                              sizeof(platform) / sizeof(WCHAR) - 1, platform, 0)) {
        wsprintfW(line, L"Platform=%s\r\n", platform);
        WriteText(line);
    } else {
        WriteNumber(L"SPI_GETPLATFORMTYPE_error", GetLastError());
    }

    ZeroMemory(&system_info, sizeof(system_info));
    GetSystemInfo(&system_info);
    WriteNumber(L"ProcessorArchitecture", system_info.wProcessorArchitecture);
    WriteNumber(L"ProcessorType", system_info.dwProcessorType);
    WriteNumber(L"PageSize", system_info.dwPageSize);
    WriteNumber(L"AllocationGranularity", system_info.dwAllocationGranularity);
    ZeroMemory(&memory, sizeof(memory));
    memory.dwLength = sizeof(memory);
    GlobalMemoryStatus(&memory);
    WriteNumber(L"TotalPhysicalMemory_OS_view", memory.dwTotalPhys);
    WriteNumber(L"AvailablePhysicalMemory_OS_view", memory.dwAvailPhys);
    WriteNumber(L"TotalVirtualMemory_OS_view", memory.dwTotalVirtual);
    WriteNumber(L"ScreenWidth", GetSystemMetrics(SM_CXSCREEN));
    WriteNumber(L"ScreenHeight", GetSystemMetrics(SM_CYSCREEN));
    ReadRegistryString(L"System\\GDI\\Drivers", L"Display");
    ReadRegistryString(L"HARDWARE\\DEVICEMAP\\KEYBD", L"DriverName");
    ReadRegistryString(L"Drivers\\BuiltIn\\SDHC", L"Dll");
    ReadRegistryString(L"Drivers\\BuiltIn\\OHCI", L"Dll");
    ReadRegistryString(L"Drivers\\BuiltIn\\RTC", L"Dll");
    if (!CloseHandle(report_file))
        report_ok = FALSE;
    report_file = INVALID_HANDLE_VALUE;
    if (!report_ok) {
        MessageBoxW(NULL, L"The report could not be written completely.",
                    L"MK500 probe", MB_OK);
        return 1;
    }
    wsprintfW(line, L"Report saved to:\r\n%s", path);
    MessageBoxW(NULL, line, L"MK500 probe", MB_OK);
    return 0;
}
