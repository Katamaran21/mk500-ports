#include <windows.h>

static HANDLE reportFile = INVALID_HANDLE_VALUE;
static OSVERSIONINFOW actualVersion;
static DWORD windowTick;

static LRESULT CALLBACK TestWindow(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    PAINTSTRUCT paint;
    HDC dc;
    HBRUSH brush;
    RECT area, bar;
    WCHAR text[160];
    MEMORYSTATUS memory;
    switch (message) {
    case WM_CREATE:
        if (!SetTimer(window, 1, 1000, NULL)) return -1;
        return 0;
    case WM_TIMER:
        windowTick = GetTickCount();
        InvalidateRect(window, NULL, FALSE);
        wsprintf(text, L"CE6CHECK GUI timer_ms=%u\r\n", windowTick);
        OutputDebugStringW(text);
        return 0;
    case WM_PAINT:
        dc = BeginPaint(window, &paint);
        GetClientRect(window, &area);
        brush = CreateSolidBrush(RGB(18, 30, 48));
        FillRect(dc, &area, brush); DeleteObject(brush);
        bar = area; bar.bottom = 44;
        brush = CreateSolidBrush(RGB(18, 126, 72));
        FillRect(dc, &bar, brush); DeleteObject(brush);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255,255,255));
        SelectObject(dc, GetStockObject(SYSTEM_FONT));
        wsprintf(text, L"Windows CE %u.%u / build %u", actualVersion.dwMajorVersion,
                 actualVersion.dwMinorVersion, actualVersion.dwBuildNumber);
        ExtTextOut(dc, 10, 14, 0, NULL, text, lstrlen(text), NULL);
        ExtTextOut(dc, 10, 61, 0, NULL, L"GWES + application: running", 27, NULL);
        ExtTextOut(dc, 10, 91, 0, NULL, L"Symbol MK500 / RAM boot", 23, NULL);
        wsprintf(text, L"Time: %u seconds", windowTick / 1000);
        ExtTextOut(dc, 10, 123, 0, NULL, text, lstrlen(text), NULL);
        memset(&memory, 0, sizeof(memory)); memory.dwLength = sizeof(memory);
        GlobalMemoryStatus(&memory);
        wsprintf(text, L"Free RAM: %u KB", memory.dwAvailPhys / 1024);
        ExtTextOut(dc, 10, 153, 0, NULL, text, lstrlen(text), NULL);
        bar.left = 10; bar.top = 193; bar.bottom = 207;
        bar.right = 30 + (windowTick / 1000) % 280;
        brush = CreateSolidBrush(RGB(40, 210, 110));
        FillRect(dc, &bar, brush); DeleteObject(brush);
        EndPaint(window, &paint);
        return 0;
    case WM_DESTROY:
        KillTimer(window, 1); PostQuitMessage(0); return 0;
    }
    return DefWindowProc(window, message, wparam, lparam);
}

static void PrintNumber(const WCHAR *label, DWORD number)
{
    WCHAR line[192], digits[16];
    CHAR ascii[192];
    DWORD count = 0, n = 0, written, i;
    while (*label && count < 160) line[count++] = *label++;
    do { digits[n++] = (WCHAR)(L'0' + (number % 10)); number /= 10; } while (number);
    while (n) line[count++] = digits[--n];
    line[count++] = L'\r'; line[count++] = L'\n'; line[count] = 0;
    OutputDebugStringW(line);
    if (reportFile != INVALID_HANDLE_VALUE) {
        for (i = 0; i < count; ++i) ascii[i] = (CHAR)line[i];
        WriteFile(reportFile, ascii, count, &written, NULL);
    }
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    OSVERSIONINFOW version = {0};
    MEMORYSTATUS memory = {0};
    DWORD initNumber = 0;
    WNDCLASS windowClass = {0};
    HWND window;
    MSG message;
    version.dwOSVersionInfoSize = sizeof(version);
    if (!GetVersionExW(&version) || version.dwMajorVersion != 6) {
        OutputDebugStringW(L"CE6CHECK: unexpected OS version; validation failed\r\n");
        return 6;
    }
    memory.dwLength = sizeof(memory);
    GlobalMemoryStatus(&memory);
    reportFile = CreateFileW(L"\\CE6-RAM-OK.txt", GENERIC_WRITE, 0, NULL,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    OutputDebugStringW(L"CE6CHECK: user application running on Windows CE 6\r\n");
    PrintNumber(L"CE6CHECK OS major=", version.dwMajorVersion);
    PrintNumber(L"CE6CHECK OS minor=", version.dwMinorVersion);
    PrintNumber(L"CE6CHECK OS build=", version.dwBuildNumber);
    PrintNumber(L"CE6CHECK physical_total_bytes=", memory.dwTotalPhys);
    PrintNumber(L"CE6CHECK physical_free_bytes=", memory.dwAvailPhys);
    PrintNumber(L"CE6CHECK ram_file_created=", reportFile != INVALID_HANDLE_VALUE);
    actualVersion = version;
    if (reportFile != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(reportFile);
        CloseHandle(reportFile);
        reportFile = INVALID_HANDLE_VALUE;
    }
    while (*command >= L'0' && *command <= L'9')
        initNumber = initNumber * 10 + (*command++ - L'0');
    windowClass.lpfnWndProc = TestWindow;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = L"MK500CE6Test";
    if (!RegisterClass(&windowClass)) {
        PrintNumber(L"CE6CHECK RegisterClass_error=", GetLastError()); return 1;
    }
    window = CreateWindow(L"MK500CE6Test", L"Windows CE 6 RAM test", WS_POPUP | WS_VISIBLE,
                          0, 0, 320, 240, NULL, NULL, instance, NULL);
    if (!window) {
        PrintNumber(L"CE6CHECK CreateWindow_error=", GetLastError()); return 2;
    }
    windowTick = GetTickCount();
    ShowWindow(window, SW_SHOW); UpdateWindow(window);
    OutputDebugStringW(L"CE6CHECK: GWES window created and painted\r\n");
    if (initNumber) SignalStarted(initNumber);
    while (GetMessage(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message); DispatchMessage(&message);
    }
    return 0;
}
