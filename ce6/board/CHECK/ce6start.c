#include <windows.h>
extern BOOL WINAPI TouchCalibrate(void);

static DWORD explorerPid;
static DWORD visibleWindows;

static void StartDeferred(LPCWSTR argument)
{
    PROCESS_INFORMATION process = {0};
    WCHAR command[32], line[256];
    lstrcpyW(command, argument);
    if (CreateProcessW(L"\\Windows\\mk500boot.exe", command, NULL, NULL, FALSE, 0,
                       NULL, NULL, NULL, &process)) {
        wsprintfW(line, L"CE6START: deferred device worker %s pid=%08X\r\n", argument, process.dwProcessId);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    } else {
        wsprintfW(line, L"CE6START: deferred device worker %s failed error=%u\r\n", argument, GetLastError());
    }
    OutputDebugStringW(line);
}

static BOOL CALLBACK FindExplorerWindow(HWND window, LPARAM unused)
{
    DWORD pid = 0;
    WCHAR name[80], title[120], line[256];
    GetWindowThreadProcessId(window, &pid);
    if (pid == explorerPid && IsWindowVisible(window)) {
        ++visibleWindows;
        if (visibleWindows == 1) {
            GetClassNameW(window, name, 80);
            GetWindowTextW(window, title, 120);
            wsprintfW(line, L"CE6START: Explorer visible window class=%s title=%s\r\n", name, title);
            OutputDebugStringW(line);
        }
    }
    return TRUE;
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    OSVERSIONINFOW version = {0};
    PROCESS_INFORMATION process = {0};
    MEMORYSTATUS memory = {0};
    WCHAR line[256];
    DWORD initNumber = 0, result;
    BOOL diagnosticReported = FALSE;
    version.dwOSVersionInfoSize = sizeof(version);
    if (!GetVersionExW(&version) || version.dwMajorVersion != 6) return 6;
    wsprintfW(line, L"CE6START: Windows CE %u.%u build %u; calibrating touchscreen\r\n",
              version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
    OutputDebugStringW(line);
    /* Every RAM boot starts with five-point calibration. Confirmation is a tap. */
    if (!TouchCalibrate()) {
        OutputDebugStringW(L"CE6START: touchscreen calibration failed; Explorer not started\r\n");
        MessageBoxW(NULL, L"Touchscreen calibration did not finish. Reset the MK500 and retry.",
                    L"MK500 touchscreen", MB_OK | MB_ICONERROR);
        return 2;
    }
    OutputDebugStringW(L"CE6START: touchscreen calibration accepted; starting Explorer\r\n");
    StartDeferred(L"/sip");
    if (!CreateProcessW(L"\\Windows\\explorer.exe", NULL, NULL, NULL, FALSE, 0,
                        NULL, NULL, NULL, &process)) {
        wsprintfW(line, L"CE6START: Explorer CreateProcess failed error=%u\r\n", GetLastError());
        OutputDebugStringW(line);
        MessageBoxW(NULL, line, L"MK500 CE6 startup", MB_OK | MB_ICONERROR);
        return 1;
    }
    explorerPid = process.dwProcessId;
    CloseHandle(process.hThread);
    while (*command >= L'0' && *command <= L'9')
        initNumber = initNumber * 10 + (*command++ - L'0');
    if (initNumber) SignalStarted(initNumber);
    for (;;) {
        result = WaitForSingleObject(process.hProcess, 5000);
        if (result != WAIT_TIMEOUT) break;
        visibleWindows = 0;
        EnumWindows(FindExplorerWindow, 0);
        memory.dwLength = sizeof(memory);
        GlobalMemoryStatus(&memory);
        wsprintfW(line, L"CE6START: Explorer alive pid=%08X windows=%u tick_ms=%u free_ram=%u\r\n",
                  explorerPid, visibleWindows, GetTickCount(), memory.dwAvailPhys);
        OutputDebugStringW(line);
        if (visibleWindows && !diagnosticReported) {
            PROCESS_INFORMATION diagnostic = {0};
            WCHAR argument[] = L"/report";
            diagnosticReported = TRUE;
            /* Each activation has its own process so the shell never waits for a driver. */
            StartDeferred(L"/sd");
            StartDeferred(L"/ethernet");
            StartDeferred(L"/keys");
            StartDeferred(L"/audio");
            if (CreateProcessW(L"\\Windows\\mk500diag.exe", argument, NULL, NULL, FALSE, 0,
                               NULL, NULL, NULL, &diagnostic)) {
                CloseHandle(diagnostic.hThread);
                CloseHandle(diagnostic.hProcess);
            } else {
                wsprintfW(line, L"CE6START: diagnostic startup failed error=%u\r\n", GetLastError());
                OutputDebugStringW(line);
            }
        }
    }
    GetExitCodeProcess(process.hProcess, &result);
    wsprintfW(line, L"CE6START: Explorer exited code=%u\r\n", result);
    OutputDebugStringW(line);
    CloseHandle(process.hProcess);
    return 0;
}
