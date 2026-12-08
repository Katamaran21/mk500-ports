#include <windows.h>
#include <pkfuncs.h>
#include <devload.h>

static HANDLE report = INVALID_HANDLE_VALUE;
static LPCWSTR reportName;

static void Log(LPCWSTR message)
{
    char ascii[512];
    DWORD i = 0, written;
    OutputDebugStringW(message);
    while (message[i] && i < sizeof(ascii)) {
        ascii[i] = message[i] < 128 ? (char)message[i] : '?';
        ++i;
    }
    if (report != INVALID_HANDLE_VALUE) {
        WriteFile(report, ascii, i, &written, NULL);
        FlushFileBuffers(report);
    }
}

static void SaveToCard(void)
{
    WCHAR source[MAX_PATH], destination[MAX_PATH];
    BOOL reopen = report != INVALID_HANDLE_VALUE;
    DWORD attributes = GetFileAttributesW(L"\\Storage Card\\MK500_RUN");
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return;
    wsprintfW(source, L"\\%s", reportName);
    wsprintfW(destination, L"\\Storage Card\\MK500_RUN\\%s", reportName);
    if (reopen) {
        FlushFileBuffers(report);
        CloseHandle(report);
        report = INVALID_HANDLE_VALUE;
    }
    CopyFileW(source, destination, FALSE);
    if (reopen) {
        report = CreateFileW(source, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, NULL);
        if (report != INVALID_HANDLE_VALUE) SetFilePointer(report, 0, NULL, FILE_END);
    }
}

static DWORD ApiState(void)
{
    DWORD state = 0;
    if (WaitForAPIReady(SH_DEVMGR_APIS, 0) == WAIT_OBJECT_0) state |= 1;
    if (WaitForAPIReady(SH_GDI, 0) == WAIT_OBJECT_0) state |= 2;
    if (WaitForAPIReady(SH_WMGR, 0) == WAIT_OBJECT_0) state |= 4;
    return state;
}

static int ActivateDeferred(LPCWSTR path)
{
    HKEY key;
    DWORD bytes = sizeof(DWORD), type = 0, previous = 0, enabled, error;
    HANDLE device;
    WCHAR line[384];
    if (WaitForAPIReady(SH_DEVMGR_APIS, 5000) != WAIT_OBJECT_0) {
        Log(L"MK500BOOT: Device Manager API unavailable\r\n");
        return 1;
    }
    error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_ALL_ACCESS, &key);
    if (error != ERROR_SUCCESS) {
        wsprintfW(line, L"MK500BOOT: cannot open %s error=%u\r\n", path, error);
        Log(line);
        return 1;
    }
    error = RegQueryValueExW(key, L"Flags", NULL, &type, (BYTE *)&previous, &bytes);
    if (error != ERROR_SUCCESS || type != REG_DWORD || bytes != sizeof(DWORD)) {
        RegCloseKey(key);
        Log(L"MK500BOOT: deferred device Flags missing or invalid\r\n");
        return 1;
    }
    enabled = previous & ~DEVFLAGS_NOLOAD;
    error = RegSetValueExW(key, L"Flags", 0, REG_DWORD, (BYTE *)&enabled, sizeof(enabled));
    if (error != ERROR_SUCCESS) {
        RegCloseKey(key);
        wsprintfW(line, L"MK500BOOT: cannot enable device error=%u\r\n", error);
        Log(line);
        return 1;
    }
    wsprintfW(line, L"MK500BOOT: activating %s flags=%08X\r\n", path, enabled);
    Log(line);
    device = ActivateDeviceEx(path, NULL, 0, NULL);
    error = device ? ERROR_SUCCESS : GetLastError();
    if (!device) RegSetValueExW(key, L"Flags", 0, REG_DWORD, (BYTE *)&previous, sizeof(previous));
    RegCloseKey(key);
    wsprintfW(line, L"MK500BOOT: activation %s device=%08X error=%u\r\n", path, device, error);
    Log(line);
    return device ? 0 : 1;
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    OSVERSIONINFOW version = {0};
    WCHAR path[MAX_PATH], line[256];
    DWORD initNumber = 0, start, lastState = 0xFFFFFFFFu, state, lastReport;
    int result = 0;
    LPCWSTR devicePath = NULL;
    (void)instance; (void)previous; (void)show;
    version.dwOSVersionInfoSize = sizeof(version);
    if (!GetVersionExW(&version) || version.dwMajorVersion != 6) return 6;
    while (*command == L' ' || *command == L'\t') ++command;
    if (lstrcmpiW(command, L"/sd") == 0) {
        reportName = L"ce6-sd-start.log";
        devicePath = L"Drivers\\BuiltIn\\MK500_SDHC";
    } else if (lstrcmpiW(command, L"/ethernet") == 0) {
        reportName = L"ce6-ethernet-start.log";
        devicePath = L"Drivers\\BuiltIn\\MK500ETH";
    } else if (lstrcmpiW(command, L"/sip") == 0) {
        reportName = L"ce6-sip-start.log";
        devicePath = L"Drivers\\BuiltIn\\SIP";
    } else if (lstrcmpiW(command, L"/keys") == 0) {
        reportName = L"ce6-keys-start.log";
        devicePath = L"Drivers\\BuiltIn\\MK500_KEYS";
    } else if (lstrcmpiW(command, L"/audio") == 0) {
        reportName = L"ce6-audio-start.log";
        devicePath = L"Drivers\\BuiltIn\\MK500_WAVE";
    } else {
        reportName = L"ce6-startup.log";
        while (*command >= L'0' && *command <= L'9')
            initNumber = initNumber * 10 + (*command++ - L'0');
    }
    wsprintfW(path, L"\\%s", reportName);
    report = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, NULL);
    if (devicePath) {
        result = ActivateDeferred(devicePath);
    } else {
        Log(L"MK500BOOT: Init monitor B4 started; B3 cache/IRQ fixes plus audio/body buttons\r\n");
        if (initNumber) SignalStarted(initNumber);
        start = lastReport = GetTickCount();
        while ((DWORD)(GetTickCount() - start) < 180000) {
            state = ApiState();
            if (state != lastState || (DWORD)(GetTickCount() - lastReport) >= 10000) {
                wsprintfW(line, L"MK500BOOT: uptime=%u device=%u GDI=%u WMGR=%u\r\n",
                          GetTickCount() - start, state & 1, (state >> 1) & 1, (state >> 2) & 1);
                Log(line);
                lastState = state;
                lastReport = GetTickCount();
                SaveToCard();
            }
            Sleep(1000);
        }
    }
    if (devicePath && (lstrcmpiW(command, L"/keys") == 0 || lstrcmpiW(command, L"/audio") == 0)) {
        /* Give the independent SD worker time to mount the card before saving. */
        DWORD retries;
        for (retries = 0; retries < 30; ++retries) {
            if (GetFileAttributesW(L"\\Storage Card\\MK500_RUN") != INVALID_FILE_ATTRIBUTES) break;
            Sleep(1000);
        }
    }
    if (report != INVALID_HANDLE_VALUE) {
        CloseHandle(report);
        report = INVALID_HANDLE_VALUE;
    }
    SaveToCard();
    return result;
}
