/* Small, native CE6 hardware check. SD writes only run from the SD R/W button,
 * use CREATE_NEW, and remove only the temporary file created by this process. */
#include <windows.h>
#include <iphlpapi.h>
#include <mmsystem.h>
#include <sipapi.h>
#include <mk500_devices.h>

#define ID_REFRESH 101
#define ID_SD 102
#define ID_APPS 103
#define ID_SAVE 104
#define ID_CLOSE 105
#define APP_STORAGE 201
#define APP_WORD 202
#define APP_IE 203
#define APP_CONTROL 204
#define APP_CMD 205
#define APP_XPLORER 206
#define APP_SIP 207
#define APP_SOUND 208
#define APP_KEYS 209
#define WM_SOUND_RESULT (WM_APP + 1)

static HWND infoWindow;
static WCHAR report[2048], lastTest[160] = L"SD R/W: not tested";
static WCHAR lastAudio[160] = L"Sound: not tested", lastKey[128] = L"Windows key event: none";
static HANDLE soundThread, soundCancel;
static BOOL testingKeys;

static BOOL QueryDevice(LPCWSTR name, DWORD code, void *output, DWORD size)
{
    DWORD actual = 0;
    BOOL okay;
    HANDLE device = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                NULL, OPEN_EXISTING, 0, NULL);
    if (device == INVALID_HANDLE_VALUE) return FALSE;
    okay = DeviceIoControl(device, code, NULL, 0, output, size, &actual, NULL) && actual == size;
    CloseHandle(device);
    return okay;
}

static BOOL DriverActive(const WCHAR *target)
{
    HKEY active, item;
    DWORD index, size, type;
    WCHAR name[48], path[256];
    BOOL found = FALSE;
    if (RegOpenKeyEx(HKEY_LOCAL_MACHINE, L"Drivers\\Active", 0, 0, &active)) return FALSE;
    for (index = 0; index < 256; ++index) {
        size = 48;
        if (RegEnumKeyEx(active, index, name, &size, NULL, NULL, NULL, NULL)) break;
        if (RegOpenKeyEx(active, name, 0, 0, &item)) continue;
        size = sizeof(path);
        if (!RegQueryValueEx(item, L"Key", NULL, &type, (BYTE *)path, &size) &&
            type == REG_SZ && size >= sizeof(WCHAR) && size <= sizeof(path)) {
            path[255] = 0;
            if (!lstrcmpiW(path, target)) found = TRUE;
        }
        RegCloseKey(item);
        if (found) break;
    }
    RegCloseKey(active);
    return found;
}

static void Snapshot(void)
{
    MEMORYSTATUS memory = {0};
    OSVERSIONINFO version = {0};
    IP_ADAPTER_INFO *adapters = NULL, *adapter;
    ULONG bytes = 0, error;
    WCHAR line[512], ip[32] = {0}, adapterName[96] = {0}, module[MAX_PATH] = {0};
    DWORD attributes;
    MK500_KEYS_STATUS keys;
    MK500_AUDIO_STATUS audio;
    version.dwOSVersionInfoSize = sizeof(version);
    GetVersionEx(&version);
    memory.dwLength = sizeof(memory);
    GlobalMemoryStatus(&memory);
    wsprintfW(report, L"CE %u.%u build %u / MK500 desktop test\r\nRAM free: %u KiB / total: %u KiB\r\n",
              version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber,
              memory.dwAvailPhys / 1024, memory.dwTotalPhys / 1024);
    attributes = GetFileAttributesW(L"\\Storage Card");
    wsprintfW(line, L"SDHC: %s / Storage Card: %s\r\n",
              DriverActive(L"Drivers\\BuiltIn\\MK500_SDHC") ? L"active" : L"inactive",
              attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) ?
              L"mounted" : L"absent");
    lstrcatW(report, line);
    error = GetAdaptersInfo(NULL, &bytes);
    if (error == ERROR_BUFFER_OVERFLOW && bytes && bytes <= 65536) {
        adapters = (IP_ADAPTER_INFO *)LocalAlloc(LPTR, bytes);
        if (adapters) error = GetAdaptersInfo(adapters, &bytes);
        else error = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (error == NO_ERROR && adapters) {
        DWORD count = 0;
        for (adapter = adapters; adapter && count < 3; adapter = adapter->Next, ++count) {
            MultiByteToWideChar(CP_ACP, 0, adapter->IpAddressList.IpAddress.String, -1, ip, 32);
            MultiByteToWideChar(CP_ACP, 0, adapter->AdapterName, -1, adapterName, 96);
            ip[31] = adapterName[95] = 0;
            wsprintfW(line, L"Net %s: %s / DHCP=%u\r\n", adapterName, ip, adapter->DhcpEnabled);
            lstrcatW(report, line);
        }
    } else {
        wsprintfW(line, L"Ethernet: no IP adapter (error %u)\r\n", error);
        lstrcatW(report, line);
    }
    if (adapters) LocalFree(adapters);
    wsprintfW(line, L"Audio devices: out=%u in=%u\r\n", waveOutGetNumDevs(), waveInGetNumDevs());
    lstrcatW(report, line);
    if (QueryDevice(L"WAV1:", IOCTL_MK500_AUDIO_STATUS, &audio, sizeof(audio)) && audio.version == 1) {
        wsprintfW(line, L"Audio: %u Hz / DMA done=%u errors=%u codec=%u\r\n",
                  audio.sampleRate, audio.dmaCompletions, audio.dmaErrors, audio.codecErrors);
        lstrcatW(report, line);
        wsprintfW(line, L"WM9713: PWR=%04X/%04X speaker=%04X PCM=%04X DIG3=%04X\r\n",
                  audio.power3c, audio.power3e, audio.speaker, audio.pcmRoute, audio.digitizer);
        lstrcatW(report, line);
    }
    if (QueryDevice(L"KYS1:", IOCTL_MK500_KEYS_STATUS, &keys, sizeof(keys)) && keys.version == 1) {
        wsprintfW(line, L"Keys Up/Enter/Down: down=%u/%u/%u press=%u/%u/%u\r\n",
                  keys.down & 1, (keys.down >> 1) & 1, (keys.down >> 2) & 1,
                  keys.presses[0], keys.presses[1], keys.presses[2]);
        lstrcatW(report, line);
        wsprintfW(line, L"Keys release=%u/%u/%u repeat=%u/%u/%u\r\n",
                  keys.releases[0], keys.releases[1], keys.releases[2],
                  keys.repeats[0], keys.repeats[1], keys.repeats[2]);
        lstrcatW(report, line);
    } else lstrcatW(report, L"Body buttons: driver inactive\r\n");
    lstrcatW(report, lastAudio); lstrcatW(report, L"\r\n");
    if (testingKeys) { lstrcatW(report, lastKey); lstrcatW(report, L"\r\n"); }
    lstrcatW(report, lastTest);
    lstrcatW(report, L"\r\nApp: ");
    GetModuleFileNameW(NULL, module, MAX_PATH);
    lstrcatW(report, module);
    lstrcatW(report, L"\r\n");
    OutputDebugStringW(L"MK500DIAG: snapshot\r\n");
    OutputDebugStringW(report);
    if (infoWindow) SetWindowTextW(infoWindow, report);
}

static DWORD WINAPI SoundTestThread(void *parameter)
{
    static const short sine[32] = {0,799,1567,2276,2896,3406,3784,4017,4096,4017,3784,3406,2896,2276,1567,799,
                                  0,-799,-1567,-2276,-2896,-3406,-3784,-4017,-4096,-4017,-3784,-3406,-2896,-2276,-1567,-799};
    HWND parent = (HWND)parameter;
    HWAVEOUT wave = NULL;
    HANDLE completion = NULL;
    short *samples = NULL;
    WAVEHDR header = {0};
    WAVEFORMATEX format = {0};
    MK500_AUDIO_STATUS before = {0}, after = {0};
    DWORD phase = 0, i, start;
    MMRESULT result = MMSYSERR_NODRIVER, closeResult;
    BOOL prepared = FALSE, finished = FALSE;
    WCHAR *message = (WCHAR *)LocalAlloc(LPTR, 160 * sizeof(WCHAR));
    if (!message) return 1;
    if (!waveOutGetNumDevs()) goto finished;
    QueryDevice(L"WAV1:", IOCTL_MK500_AUDIO_STATUS, &before, sizeof(before));
    completion = CreateEvent(NULL, FALSE, FALSE, NULL);
    samples = (short *)LocalAlloc(LPTR, 8000 * sizeof(short));
    if (!completion || !samples) { result = MMSYSERR_NOMEM; goto finished; }
    for (i = 0; i < 8000; ++i) {
        samples[i] = sine[(phase >> 11) & 31];
        phase = (phase + 3604) & 0xFFFF;
    }
    format.wFormatTag = WAVE_FORMAT_PCM; format.nChannels = 1; format.nSamplesPerSec = 8000;
    format.wBitsPerSample = 16; format.nBlockAlign = 2; format.nAvgBytesPerSec = 16000;
    result = waveOutOpen(&wave, WAVE_MAPPER, &format, (DWORD)completion, 0, CALLBACK_EVENT);
    if (result) goto finished;
    header.lpData = (LPSTR)samples; header.dwBufferLength = 8000 * sizeof(short);
    result = waveOutPrepareHeader(wave, &header, sizeof(header));
    if (result) goto finished;
    prepared = TRUE;
    result = waveOutWrite(wave, &header, sizeof(header));
    if (result) goto finished;
    start = GetTickCount();
    while ((DWORD)(GetTickCount() - start) < 5000) {
        if (header.dwFlags & WHDR_DONE) { finished = TRUE; break; }
        if (WaitForSingleObject(soundCancel, 0) == WAIT_OBJECT_0) break;
        WaitForSingleObject(completion, 100);
    }
    if (!finished) result = MMSYSERR_ERROR;
finished:
    if (wave) {
        waveOutReset(wave);
        if (prepared) waveOutUnprepareHeader(wave, &header, sizeof(header));
        closeResult = waveOutClose(wave);
        if (!result && closeResult) result = closeResult;
    }
    if (completion) CloseHandle(completion);
    if (samples) LocalFree(samples);
    if (QueryDevice(L"WAV1:", IOCTL_MK500_AUDIO_STATUS, &after, sizeof(after)) &&
        (after.dmaErrors != before.dmaErrors || after.codecErrors != before.codecErrors)) result = MMSYSERR_ERROR;
    if (!result && finished)
        wsprintfW(message, L"Sound: DMA completed (%u blocks). Confirm the 1-second tone by ear.",
                  after.dmaCompletions - before.dmaCompletions);
    else wsprintfW(message, L"Sound: FAIL error=%u done=%u DMA errors=%u codec=%u",
                   result, after.dmaCompletions - before.dmaCompletions, after.dmaErrors, after.codecErrors);
    if (!PostMessageW(parent, WM_SOUND_RESULT, 0, (LPARAM)message)) LocalFree(message);
    return result;
}

static void StartSoundTest(HWND parent)
{
    if (soundThread && WaitForSingleObject(soundThread, 0) == WAIT_OBJECT_0) {
        CloseHandle(soundThread); soundThread = NULL;
        if (soundCancel) { CloseHandle(soundCancel); soundCancel = NULL; }
    }
    if (soundThread) return;
    soundCancel = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!soundCancel) return;
    soundThread = CreateThread(NULL, 0, SoundTestThread, parent, 0, NULL);
    if (!soundThread) {
        CloseHandle(soundCancel); soundCancel = NULL;
        lstrcpyW(lastAudio, L"Sound: cannot create test thread");
    } else lstrcpyW(lastAudio, L"Sound: playing a quiet 1-second tone; touchscreen stays available");
    Snapshot();
}

static void TestSD(HWND parent)
{
    static const char pattern[] = "MK500 CE6 SD read/write verification\r\n0123456789abcdefghijklmnopqrstuvwxyz\r\n";
    HANDLE file;
    WCHAR path[MAX_PATH];
    char actual[sizeof(pattern)];
    DWORD bytes = 0, error = 0;
    BOOL okay;
    wsprintfW(path, L"\\Storage Card\\MK500TEST-%08X-%08X.tmp", GetCurrentProcessId(), GetTickCount());
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        wsprintfW(lastTest, L"SD R/W: create failed, error %u", GetLastError());
        Snapshot();
        return;
    }
    okay = WriteFile(file, pattern, sizeof(pattern), &bytes, NULL) && bytes == sizeof(pattern);
    if (okay) okay = FlushFileBuffers(file);
    if (!okay) error = GetLastError();
    CloseHandle(file);
    if (okay) {
        file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        okay = file != INVALID_HANDLE_VALUE;
        if (okay) {
            okay = ReadFile(file, actual, sizeof(actual), &bytes, NULL) &&
                   bytes == sizeof(pattern) && !memcmp(actual, pattern, sizeof(pattern));
            if (!okay) error = GetLastError();
            CloseHandle(file);
        } else error = GetLastError();
    }
    if (!DeleteFileW(path)) {
        wsprintfW(lastTest, L"SD R/W: %s; temp cleanup error %u", okay ? L"PASS" : L"FAIL", GetLastError());
    } else if (okay) lstrcpyW(lastTest, L"SD R/W: PASS (write, flush, reopen, compare)");
    else wsprintfW(lastTest, L"SD R/W: FAIL, error %u", error);
    Snapshot();
}

static void SaveReport(HWND parent)
{
    WCHAR path[MAX_PATH], message[384];
    char utf8[4096];
    HANDLE file;
    DWORD bytes;
    int count;
    Snapshot();
    wsprintfW(path, L"\\Storage Card\\MK500-CE6-TEST-%08X.txt", GetTickCount());
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        wsprintfW(path, L"\\MK500-CE6-TEST-%08X.txt", GetTickCount());
        file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (file == INVALID_HANDLE_VALUE) {
        MessageBoxW(parent, L"Cannot create the report file.", L"MK500 Test", MB_OK);
        return;
    }
    count = WideCharToMultiByte(CP_UTF8, 0, report, -1, utf8, sizeof(utf8), NULL, NULL);
    if (count > 0 && WriteFile(file, utf8, count - 1, &bytes, NULL) && bytes == (DWORD)(count - 1)) {
        wsprintfW(message, L"Saved: %s", path);
    } else lstrcpyW(message, L"Report write failed.");
    CloseHandle(file);
    MessageBoxW(parent, message, L"MK500 Test", MB_OK);
}

static void Launch(HWND parent, UINT id)
{
    PROCESS_INFORMATION process = {0};
    WCHAR arguments[64], line[192];
    const WCHAR *application = NULL;
    arguments[0] = 0;
    switch (id) {
    case APP_STORAGE: application = L"\\Windows\\explorer.exe"; lstrcpyW(arguments, L"\"\\Storage Card\""); break;
    case APP_WORD: application = L"\\Windows\\pword.exe"; break;
    case APP_IE: application = L"\\Windows\\iesample.exe"; break;
    case APP_CONTROL: application = L"\\Windows\\control.exe"; break;
    case APP_CMD: application = L"\\Windows\\cmd.exe"; break;
    case APP_XPLORER: application = L"\\Windows\\xplorer.exe"; break;
    case APP_SIP: SipShowIM(SIPF_ON); return;
    case APP_SOUND: StartSoundTest(parent); return;
    case APP_KEYS:
        testingKeys = TRUE;
        SetFocus(parent);
        SetTimer(parent, 1, 200, NULL);
        Snapshot();
        return;
    }
    if (!application) return;
    if (!CreateProcessW(application, arguments, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &process)) {
        wsprintfW(line, L"Cannot start %s (error %u)", application, GetLastError());
        MessageBoxW(parent, line, L"MK500 Test", MB_OK | MB_ICONERROR);
    } else {
        wsprintfW(line, L"MK500DIAG: launched %s pid=%08X\r\n", application, process.dwProcessId);
        OutputDebugStringW(line);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}

static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    static const WCHAR *buttons[] = {L"Refresh", L"SD R/W", L"Apps", L"Save", L"Close"};
    DWORD i;
    HWND button;
    HMENU menu;
    POINT point;
    switch (message) {
    case WM_CREATE:
        infoWindow = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY,
                                   6, 5, 304, 150, window, NULL, NULL, NULL);
        SendMessageW(infoWindow, WM_SETFONT, (WPARAM)GetStockObject(SYSTEM_FONT), TRUE);
        for (i = 0; i < 5; ++i) {
            button = CreateWindowW(L"BUTTON", buttons[i], WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                   4 + i * 62, 158, 60, 25, window, (HMENU)(ID_REFRESH + i), NULL, NULL);
            SendMessageW(button, WM_SETFONT, (WPARAM)GetStockObject(SYSTEM_FONT), TRUE);
        }
        Snapshot();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wparam)) {
        case ID_REFRESH: Snapshot(); break;
        case ID_SD: TestSD(window); break;
        case ID_SAVE: SaveReport(window); break;
        case ID_CLOSE: DestroyWindow(window); break;
        case ID_APPS:
            menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, APP_STORAGE, L"Storage Card");
            AppendMenuW(menu, MF_STRING, APP_WORD, L"WordPad");
            AppendMenuW(menu, MF_STRING, APP_IE, L"Internet Explorer");
            AppendMenuW(menu, MF_STRING, APP_CONTROL, L"Control Panel");
            AppendMenuW(menu, MF_STRING, APP_CMD, L"Command prompt");
            AppendMenuW(menu, MF_STRING, APP_XPLORER, L"Xplorer");
            AppendMenuW(menu, MF_STRING, APP_SIP, L"On-screen keyboard");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, APP_SOUND, L"Sound test (1-second tone)");
            AppendMenuW(menu, MF_STRING, APP_KEYS, L"Body buttons test (Up/Enter/Down)");
            point.x = 128; point.y = 154;
            ClientToScreen(window, &point);
            TrackPopupMenuEx(menu, TPM_LEFTALIGN | TPM_BOTTOMALIGN, point.x, point.y, window, NULL);
            DestroyMenu(menu);
            break;
        default: Launch(window, LOWORD(wparam)); break;
        }
        return 0;
    case WM_TIMER: if (testingKeys) Snapshot(); return 0;
    case WM_KEYDOWN: case WM_KEYUP:
        if (testingKeys) {
            wsprintfW(lastKey, L"Windows key event: %s %s (VK=%02X)",
                      wparam == VK_UP ? L"Up" : wparam == VK_DOWN ? L"Down" : wparam == VK_RETURN ? L"Enter" : L"other",
                      message == WM_KEYDOWN ? L"DOWN" : L"UP", (UINT)wparam);
            Snapshot();
        }
        return 0;
    case WM_SOUND_RESULT:
        wcsncpy(lastAudio, (LPCWSTR)lparam, 159);
        lastAudio[159] = 0;
        LocalFree((void *)lparam);
        if (soundThread) { WaitForSingleObject(soundThread, 1000); CloseHandle(soundThread); soundThread = NULL; }
        if (soundCancel) { CloseHandle(soundCancel); soundCancel = NULL; }
        Snapshot();
        return 0;
    case WM_DESTROY:
        KillTimer(window, 1);
        if (soundCancel) SetEvent(soundCancel);
        if (soundThread) { WaitForSingleObject(soundThread, 2000); CloseHandle(soundThread); soundThread = NULL; }
        if (soundCancel) { CloseHandle(soundCancel); soundCancel = NULL; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    WNDCLASSW windowClass = {0};
    MSG message;
    OSVERSIONINFO version = {0};
    version.dwOSVersionInfoSize = sizeof(version);
    GetVersionEx(&version);
    if (version.dwMajorVersion != 6) {
        MessageBoxW(NULL, L"Run this test after booting Windows CE 6.", L"MK500 Test", MB_OK);
        return 6;
    }
    if (!lstrcmpW(command, L"/report")) { Snapshot(); return 0; }
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    windowClass.lpszClassName = L"MK500Diag";
    if (!RegisterClassW(&windowClass)) return 1;
    if (!CreateWindowW(L"MK500Diag", L"MK500 Test", WS_VISIBLE | WS_CAPTION | WS_SYSMENU,
                       0, 0, 320, 214, NULL, NULL, instance, NULL)) return 2;
    while (GetMessageW(&message, NULL, 0, 0)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}
