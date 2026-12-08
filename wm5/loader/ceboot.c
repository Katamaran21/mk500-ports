#pragma warning(push)
#pragma warning(disable: 4115 4201 4214)
#include <windows.h>
#pragma warning(pop)
#include "image.h"
#include "mk500_handoff.h"
#include "expected_image.h"

#ifndef PAGE_PHYSICAL
#define PAGE_PHYSICAL 0x400
#endif
#define CONTROL_BYTES 0x80000u
#define CODE_OFFSET 0x4000u
#define ARGS_OFFSET 0x5000u
#define HANDOFF_OFFSET 0x5100u
#define MOVES_OFFSET 0x5200u
#define SCRATCH_OFFSET 0x70000u
#define CACHE_SYNC_INSTRUCTIONS 1u
#define CACHE_SYNC_WRITEBACK 2u

extern BOOL WINAPI SetKMode(BOOL kernelMode);
extern DWORD WINAPI SetProcPermissions(DWORD permissions);
extern LPVOID WINAPI AllocPhysMem(DWORD bytes, DWORD protection, DWORD alignmentMask,
                                 DWORD flags, DWORD *physicalAddress);
extern BOOL WINAPI FreePhysMem(LPVOID address);
extern BOOL WINAPI LockPages(LPVOID address, DWORD bytes, DWORD *pfns, DWORD flags);
extern BOOL WINAPI UnlockPages(LPVOID address, DWORD bytes);
extern BOOL WINAPI VirtualCopy(LPVOID destination, LPVOID source, DWORD bytes, DWORD flags);
extern void WINAPI CacheRangeFlush(LPVOID address, DWORD bytes, DWORD flags);
extern DWORD MK500ReadCpsr(void);
extern void MK500ReadCpu(DWORD *state);
extern const BYTE MK500TrampolineBegin[], MK500TrampolineEnd[];

typedef struct BOOT_ARGS {
    DWORD sourcePA, destinationPA, bytes, entryPA;
    DWORD controlPA, newTTBR, codePA, stackPA;
    DWORD handoffPA, reserved, sourceL1VA, expectedTTBR;
    DWORD flatChecksum, controlVA, argsPA;
    DWORD movesPA, moveCount;
} BOOT_ARGS;
typedef DWORD (*BOOT_FUNCTION)(BOOT_ARGS *args);
typedef char HandoffMustBe80Bytes[(sizeof(MK500_HANDOFF) == 80u) ? 1 : -1];
typedef char BootArgumentsMustBe68Bytes[(sizeof(BOOT_ARGS) == 68u) ? 1 : -1];
typedef char MovesMustFitBeforeScratch[(MOVES_OFFSET + MK500_MAX_PAGE_MOVES * sizeof(RAM_MOVE) <= SCRATCH_OFFSET) ? 1 : -1];
typedef char ScratchMustFitBeforeStack[(SCRATCH_OFFSET + MK500_PAGE_BYTES <= CONTROL_BYTES - 0x100u) ? 1 : -1];

static BIN_IMAGE image;
static HANDLE report = INVALID_HANDLE_VALUE;
static WCHAR imagePath[MAX_PATH], reportPath[MAX_PATH];
static LPVOID stage, control, sourceL1, lcdMap, clockMap;
static DWORD stageBytes, stagePages, controlPA;
static U32 moveCount;
static U32 stagePhysical[MK500_MAX_IMAGE_PAGES];
static DWORD stageLockedBytes;
static MK500_HANDOFF handoff;

#ifdef MK500_LAB_AUTORUN
extern BOOL WINAPI GetSystemMemoryDivision(DWORD *storePages, DWORD *ramPages, DWORD *pageSize);
extern DWORD WINAPI SetSystemMemoryDivision(DWORD storePages);
static DWORD labOriginalStorePages;
static BOOL labDivisionChanged;
#endif

static void Log(const WCHAR *text)
{
    CHAR ascii[768];
    DWORD n = 0, written;
    OutputDebugStringW(text);
    while (text[n] && n < sizeof(ascii)) {
        ascii[n] = text[n] < 128 ? (CHAR)text[n] : '?'; ++n;
    }
    if (report != INVALID_HANDLE_VALUE) WriteFile(report, ascii, n, &written, NULL);
}

static void LogValue(const WCHAR *name, DWORD value)
{
    WCHAR line[256];
    wsprintfW(line, L"%s=%u (0x%08X)\r\n", name, value, value); Log(line);
}

#ifdef MK500_LAB_AUTORUN
static void PrepareLabMemory(void)
{
    DWORD storePages, ramPages, pageSize, targetPages, result;
    MEMORYSTATUS memory;
    if (!GetSystemMemoryDivision(&storePages, &ramPages, &pageSize) || pageSize != 4096) return;
    targetPages = 1024; /* Four MiB at the PXA270's 4 KiB page size. */
    if (storePages <= targetPages) return;
    labOriginalStorePages = storePages;
    LogValue(L"LAB_store_RAM_bytes_before", storePages * pageSize);
    result = SetSystemMemoryDivision(targetPages);
    LogValue(L"LAB_memory_division_result", result);
    if (GetSystemMemoryDivision(&storePages, &ramPages, &pageSize))
        labDivisionChanged = storePages != labOriginalStorePages;
    ZeroMemory(&memory, sizeof(memory)); memory.dwLength = sizeof(memory);
    GlobalMemoryStatus(&memory);
    LogValue(L"LAB_free_RAM_bytes_after", memory.dwAvailPhys);
}
#endif

static BOOL SetPaths(BOOL checkOnly)
{
    DWORD length, directory = 0, i;
    length = GetModuleFileNameW(NULL, imagePath, MAX_PATH);
    if (!length || length >= MAX_PATH) return FALSE;
    for (i = 0; i < length; ++i) if (imagePath[i] == L'\\') directory = i + 1;
    if (!directory || directory + 12 >= MAX_PATH) return FALSE;
    for (i = 0; i < directory; ++i) reportPath[i] = imagePath[i];
    lstrcpyW(imagePath + directory, L"NK.BIN");
    lstrcpyW(reportPath + directory, checkOnly ? L"wm5check.log" : L"wm5boot.log");
    return TRUE;
}

static LPVOID MapPhysical(DWORD pa, DWORD bytes)
{
    LPVOID address = VirtualAlloc(NULL, bytes, MEM_RESERVE, PAGE_NOACCESS);
    if (address && !VirtualCopy(address, (LPVOID)(pa >> 8), bytes,
                                PAGE_PHYSICAL | PAGE_READWRITE | PAGE_NOCACHE)) {
        VirtualFree(address, 0, MEM_RELEASE); address = NULL;
    }
    return address;
}

static LPVOID AllocateOutsideImage(DWORD bytes, DWORD mask, DWORD *pa)
{
    LPVOID held[256], result = NULL;
    DWORD count = 0, currentPA = 0;
    WCHAR line[192];
    while (count < 256) {
        LPVOID candidate = AllocPhysMem(bytes, PAGE_READWRITE | PAGE_NOCACHE, mask, 0, &currentPA);
        if (!candidate) {
            wsprintfW(line, L"WM5BOOT: control allocation failed after %u rejects; bytes=%u error=%u\r\n",
                      count, bytes, GetLastError());
            Log(line);
            break;
        }
        if (RamAllocationSafe(currentPA, bytes, image.span) && !(currentPA & mask)) {
            result = candidate; *pa = currentPA; break;
        }
        if (count < 4 || !(count & 15)) {
            wsprintfW(line, L"WM5BOOT: skipping control candidate PA=%08X bytes=%u attempt=%u\r\n",
                      currentPA, bytes, count);
            Log(line);
        }
        held[count++] = candidate;
    }
    while (count) FreePhysMem(held[--count]);
    return result;
}

static BOOL ReadHardware(DWORD *cpu, WCHAR *error)
{
    volatile DWORD *lcd, *clocks;
    DWORD i, sum = 0;
    MK500ReadCpu(cpu);
    LogValue(L"CPSR", cpu[0]); LogValue(L"CPUID", cpu[1]);
    LogValue(L"SCTLR", cpu[2]); LogValue(L"TTBR", cpu[3]); LogValue(L"DACR", cpu[4]);
    LogValue(L"FCSE_PID", cpu[5]);
    if ((cpu[1] & 0xFFFFFFF0u) != 0x69054110u || !(cpu[2] & 1u)) {
        lstrcpyW(error, L"This loader requires PXA270 and the running CE5 MMU."); return FALSE;
    }
    cpu[3] &= ~0x3FFFu;
    if (cpu[3] < MK500_RAM_PA || cpu[3] > MK500_RAM_PA + MK500_RAM_BYTES - 0x4000u) {
        lstrcpyW(error, L"The CE5 page directory is outside the 64 MiB RAM range."); return FALSE;
    }
    sourceL1 = MapPhysical(cpu[3], 0x4000);
    lcdMap = MapPhysical(0x44000000, 0x1000);
    clockMap = MapPhysical(0x41300000, 0x1000);
    if (!sourceL1 || !lcdMap || !clockMap) {
        lstrcpyW(error, L"Cannot map the CE5 page directory or PXA270 LCD registers."); return FALSE;
    }
    LogValue(L"L1_RAM_mapping", ((volatile DWORD *)sourceL1)[0x8C0]);
    if ((((volatile DWORD *)sourceL1)[0x8C0] & 0xFFF00003u) != 0xA0000002u) {
        lstrcpyW(error, L"CE5 RAM is not mapped from 8C000000 to A0000000."); return FALSE;
    }
    lcd = (volatile DWORD *)lcdMap; clocks = (volatile DWORD *)clockMap;
    ZeroMemory(&handoff, sizeof(handoff));
    handoff.magic = MK500_HANDOFF_MAGIC; handoff.version = MK500_HANDOFF_VERSION;
    handoff.bytes = sizeof(handoff); handoff.flags = MK500_HANDOFF_LCD;
    handoff.cpuId = cpu[1]; handoff.cpuControl = cpu[2];
    handoff.clockCCCR = clocks[0]; handoff.clockCKEN = clocks[1];
    LogValue(L"CCCR", clocks[0]); LogValue(L"CKEN", clocks[1]);
    for (i = 0; i < 6; ++i) {
        WCHAR label[32]; handoff.lccr[i] = lcd[i];
        wsprintfW(label, L"LCCR%u", i); LogValue(label, handoff.lccr[i]);
    }
#ifdef MK500_LAB_AUTORUN
    /* Synthetic panel state is permitted only in an explicitly compiled lab loader. */
    if (!(handoff.lccr[0] & 1u)) {
        handoff.flags |= MK500_HANDOFF_LAB;
        handoff.lccr[0] = 0x002000F9u;
        handoff.lccr[1] = 319u | (7u<<10) | (7u<<16) | (7u<<24);
        handoff.lccr[2] = 239u | (1u<<10) | (1u<<16) | (1u<<24);
        handoff.lccr[3] = (4u<<24) | 5u;
        handoff.lccr[4] = handoff.lccr[5] = 0;
        Log(L"LAB ONLY: synthetic LCD handoff selected\r\n");
    }
#endif
    if (!(handoff.lccr[0] & 1u) || (handoff.lccr[0] & ((1u<<2)|(1u<<22))) ||
        (handoff.lccr[1] & 0x3FFu) != 319u || (handoff.lccr[2] & 0x3FFu) != 239u ||
        ((handoff.lccr[3] >> 24) & 7u) != 4u || (handoff.lccr[3] & (1u<<29))) {
        lstrcpyW(error, L"The active LCD is not a supported 320x240 16-bit panel. See LCCR values in the WM5 log.");
        return FALSE;
    }
    handoff.width = 320; handoff.height = 240; handoff.stride = 640;
    handoff.framebufferPA = MK500_FRAMEBUFFER_PA;
    handoff.framebufferBytes = MK500_FRAMEBUFFER_BYTES;
    for (i = 0; i < sizeof(handoff)/4; ++i) sum += ((DWORD *)&handoff)[i];
    handoff.checksum = 0u - sum;
    return TRUE;
}

static int ReadImageBytes(void *context, U8 *output, U32 bytes)
{
    DWORD read = 0;
    return ReadFile((HANDLE)context, output, bytes, &read, NULL) && read == bytes;
}

static BOOL PrepareImage(WCHAR *error)
{
    HANDLE file;
    DWORD bytes, high = 0, read = 0;
    U8 header[15], digest[32];
    const char *reason;
    BOOL okay = FALSE;
    file = CreateFileW(imagePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        lstrcpyW(error, L"Cannot open NK.BIN next to this WM5 loader."); return FALSE;
    }
    bytes = GetFileSize(file, &high);
    if (high || bytes != MK500_EXPECTED_BIN_BYTES) {
        CloseHandle(file); lstrcpyW(error, L"NK.BIN has a different size. Copy the matching WM5_RUN image."); return FALSE;
    }
    if (!ReadFile(file, header, sizeof(header), &read, NULL) || read != sizeof(header)) {
        lstrcpyW(error, L"NK.BIN header could not be read."); goto done;
    }
    reason = ParseBinHeader(header, bytes, &image);
    if (reason) {
        MultiByteToWideChar(CP_ACP, 0, reason, -1, error, 512); goto done;
    }
    LogValue(L"image_base_VA", image.base); LogValue(L"image_span", image.span);
#ifdef MK500_LAB_AUTORUN
    PrepareLabMemory();
#endif
    /* Only the 512 KiB control block needs contiguous physical RAM.
     * Image pages can be fragmented; the checked move plan orders their copies. */
    control = AllocateOutsideImage(CONTROL_BYTES, 0x3FFFu, &controlPA);
    if (!control) { lstrcpyW(error, L"Cannot allocate the 512 KiB boot control block. See allocation details in the WM5 log."); goto done; }
    ZeroMemory(control, CONTROL_BYTES);
    LogValue(L"control_PA", controlPA); LogValue(L"control_VA", (DWORD)control);
    stageBytes = (image.span + 4095u) & ~4095u;
    stagePages = stageBytes / 4096u;
    stage = VirtualAlloc(NULL, stageBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!stage) {
        LogValue(L"staging_VirtualAlloc_error", GetLastError());
        lstrcpyW(error, L"Cannot reserve virtual RAM for the image. See VirtualAlloc error in the WM5 log.");
        goto done;
    }
    LogValue(L"staging_VA", (DWORD)stage); LogValue(L"staging_bytes", stageBytes);
    while (stageLockedBytes < stageBytes) {
        DWORD pinBytes = stageBytes - stageLockedBytes;
        if (pinBytes > 0x100000u) pinBytes = 0x100000u;
        if (!LockPages((BYTE *)stage + stageLockedBytes, pinBytes,
                       (DWORD *)(stagePhysical + stageLockedBytes / 4096u), 1u /* LOCKFLAG_WRITE */)) {
            LogValue(L"staging_LockPages_error", GetLastError());
            LogValue(L"staging_locked_prefix_bytes", stageLockedBytes);
            lstrcpyW(error, L"Cannot pin the image pages in RAM. See LockPages error in the WM5 log.");
            goto done;
        }
        stageLockedBytes += pinBytes;
    }
    {
        U32 shift = 0, minimum = 0xFFFFFFFFu, maximum = 0, i;
        LogValue(L"staging_pinned_pages", stagePages);
        LogValue(L"staging_first_raw_PFN", stagePhysical[0]);
        if (stagePages > 1) LogValue(L"staging_second_raw_PFN", stagePhysical[1]);
        LogValue(L"staging_last_raw_PFN", stagePhysical[stagePages - 1]);
        reason = NormalizePinnedPages(stagePhysical, stagePages, stagePhysical, &shift);
        if (reason) { MultiByteToWideChar(CP_ACP, 0, reason, -1, error, 512); goto done; }
        for (i = 0; i < stagePages; ++i) {
            if (stagePhysical[i] < minimum) minimum = stagePhysical[i];
            if (stagePhysical[i] > maximum) maximum = stagePhysical[i];
        }
        LogValue(L"staging_PFN_shift", shift);
        LogValue(L"staging_first_PA", stagePhysical[0]); LogValue(L"staging_min_PA", minimum);
        LogValue(L"staging_max_PA", maximum);
    }
    reason = BuildPageMovePlan(stagePhysical, stagePages, image.span, controlPA, CONTROL_BYTES,
                              controlPA + SCRATCH_OFFSET, (RAM_MOVE *)((BYTE *)control + MOVES_OFFSET),
                              MK500_MAX_PAGE_MOVES, &moveCount);
    if (reason) { MultiByteToWideChar(CP_ACP, 0, reason, -1, error, 512); goto done; }
    LogValue(L"staging_page_moves", moveCount);
    ZeroMemory((BYTE *)stage + image.span, stageBytes - image.span);
    if (SetFilePointer(file, 0, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) {
        lstrcpyW(error, L"NK.BIN could not be rewound for streaming."); goto done;
    }
    reason = LoadBinStream(ReadImageBytes, file, bytes, (U8 *)stage,
                           stageBytes, &image, digest);
    if (reason) { MultiByteToWideChar(CP_ACP, 0, reason, -1, error, 512); goto done; }
    if (!BytesEqual(digest, mk500ExpectedSha256, 32)) {
        lstrcpyW(error, L"NK.BIN SHA256 does not match this loader. The image is changed or belongs to another device."); goto done;
    }
    LogValue(L"entry_PA", MK500_IMAGE_PA + image.entry - image.base); LogValue(L"records", image.count);
    reason = CheckRom((const U8 *)stage, &image);
    if (reason) { MultiByteToWideChar(CP_ACP, 0, reason, -1, error, 512); goto done; }
    Log(L"WM5BOOT: MK500 image, SHA256, checksums, CE5 kernel and WM5 system modules verified\r\n");
    okay = TRUE;
done:
    CloseHandle(file); return okay;
}

static void Cleanup(void)
{
    while (stageLockedBytes) {
        DWORD unlockBytes = stageLockedBytes & 0xFFFFFu;
        if (!unlockBytes) unlockBytes = 0x100000u;
        stageLockedBytes -= unlockBytes;
        UnlockPages((BYTE *)stage + stageLockedBytes, unlockBytes);
    }
    if (stage) VirtualFree(stage, 0, MEM_RELEASE);
    if (control) FreePhysMem(control);
    if (sourceL1) VirtualFree(sourceL1, 0, MEM_RELEASE);
    if (lcdMap) VirtualFree(lcdMap, 0, MEM_RELEASE);
    if (clockMap) VirtualFree(clockMap, 0, MEM_RELEASE);
#ifdef MK500_LAB_AUTORUN
    if (labDivisionChanged) {
        LogValue(L"LAB_restore_memory_division_result", SetSystemMemoryDivision(labOriginalStorePages));
        labDivisionChanged = FALSE;
    }
#endif
    if (report != INVALID_HANDLE_VALUE) { FlushFileBuffers(report); CloseHandle(report); report = INVALID_HANDLE_VALUE; }
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    OSVERSIONINFOW version;
    MEMORYSTATUS memory;
    DWORD cpu[6], oldPermissions = 0, codeBytes, bootResult, exitCode = 1;
    BOOL oldKernelMode = FALSE, privileged = FALSE, checkOnly = FALSE;
    WCHAR error[512] = {0};
    BOOT_ARGS *args;
    BOOT_FUNCTION boot;
    (void)instance; (void)previous; (void)show;
    while (*command == L' ' || *command == L'\t') ++command;
    if (*command && lstrcmpiW(command, L"/check") != 0 && lstrcmpiW(command, L"/boot") != 0) {
        MessageBoxW(NULL, L"Use WM5BOOT.EXE with no arguments, /check, or /boot.", L"MK500 WM5 test", MB_OK); return 1;
    }
    checkOnly = lstrcmpiW(command, L"/check") == 0;
#ifdef MK500_CHECK_ONLY
    checkOnly = TRUE;
#endif
    if (!SetPaths(checkOnly)) return 1;
    report = CreateFileW(reportPath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, NULL);
    if (report == INVALID_HANDLE_VALUE) {
        lstrcpyW(error, L"Cannot create the WM5 log next to the loader. Check that the SD card is writable."); goto done;
    }
#if defined(MK500_WM5_EXTENDED_BUILD)
    Log(L"WM5BOOT: Symbol MK500 / PXA270 / WM5 RAM loader A5 (SD apps, sound, Ethernet)\r\n");
#elif defined(MK500_WM5_DEVICE_BUILD)
    Log(L"WM5BOOT: Symbol MK500 / PXA270 / WM5 RAM loader A4 (SD, sound, body keys)\r\n");
#elif defined(MK500_WM5_SYSTEM_BUILD)
    Log(L"WM5BOOT: Symbol MK500 / PXA270 / WM5 adaptation RAM loader A3 (apps and memory diagnostics)\r\n");
#elif defined(MK500_WM5_TOUCH_BUILD)
    Log(L"WM5BOOT: Symbol MK500 / PXA270 / WM5 adaptation RAM loader A2 (touch and calibration)\r\n");
#else
    Log(L"WM5BOOT: Symbol MK500 / PXA270 / WM5 adaptation RAM loader A1\r\n");
#endif
    ZeroMemory(&version, sizeof(version)); version.dwOSVersionInfoSize = sizeof(version);
    if (!GetVersionExW(&version) || version.dwMajorVersion != 5 ||
        GetSystemMetrics(SM_CXSCREEN) != 320 || GetSystemMetrics(SM_CYSCREEN) != 240) {
        lstrcpyW(error, L"Run this loader on the Symbol MK500 with the original Windows CE5 and a 320x240 screen."); goto done;
    }
    LogValue(L"OS_major", version.dwMajorVersion); LogValue(L"OS_build", version.dwBuildNumber);
    ZeroMemory(&memory, sizeof(memory)); memory.dwLength = sizeof(memory); GlobalMemoryStatus(&memory);
    LogValue(L"free_RAM_bytes", memory.dwAvailPhys);
    oldKernelMode = SetKMode(TRUE);
    if ((MK500ReadCpsr() & 0x1Fu) != 0x1Fu && (MK500ReadCpsr() & 0x1Fu) != 0x13u) {
        lstrcpyW(error, L"SetKMode did not grant privileged ARM mode."); goto done;
    }
    privileged = TRUE;
    oldPermissions = SetProcPermissions(0xFFFFFFFFu);
    if (!PrepareImage(error) || !ReadHardware(cpu, error)) goto done;
    codeBytes = (DWORD)(MK500TrampolineEnd - MK500TrampolineBegin);
    if (!codeBytes || codeBytes > ARGS_OFFSET - CODE_OFFSET) {
        lstrcpyW(error, L"Internal loader layout check failed."); goto done;
    }
    CopyMemory((BYTE *)control + CODE_OFFSET, MK500TrampolineBegin, codeBytes);
    CopyMemory((BYTE *)control + HANDOFF_OFFSET, &handoff, sizeof(handoff));
    args = (BOOT_ARGS *)((BYTE *)control + ARGS_OFFSET);
    args->sourcePA = 0; args->destinationPA = MK500_IMAGE_PA; args->bytes = image.span;
    args->entryPA = MK500_IMAGE_PA + image.entry - image.base;
    args->controlPA = args->newTTBR = controlPA;
    args->codePA = controlPA + CODE_OFFSET; args->stackPA = controlPA + CONTROL_BYTES - 0x100u;
    args->handoffPA = controlPA + HANDOFF_OFFSET;
    args->sourceL1VA = (DWORD)sourceL1; args->expectedTTBR = cpu[3];
    args->flatChecksum = SumBytes((const U8 *)stage, image.span);
    args->controlVA = (DWORD)control; args->argsPA = controlPA + ARGS_OFFSET;
    args->movesPA = controlPA + MOVES_OFFSET; args->moveCount = moveCount;
    LogValue(L"trampoline_bytes", codeBytes); LogValue(L"flat_checksum", args->flatChecksum);
    Log(L"WM5BOOT: CHECK_OK; image pages pinned, move plan verified; CE5 allocations only, no hardware handoff\r\n");
    if (report != INVALID_HANDLE_VALUE) FlushFileBuffers(report);
    if (checkOnly) { exitCode = 0; goto done; }
#ifndef MK500_LAB_AUTORUN
    if (MessageBoxW(NULL,
#if defined(MK500_WM5_EXTENDED_BUILD)
        L"Start MK500 WM5 A5?\r\n\r\nSave your CE5 work before restarting.\r\nCalibrate five crosses, then use MK500 Hardware and MK500 Network in Start / Programs.\r\n\r\nPower cycle returns to the factory system.",
#elif defined(MK500_WM5_DEVICE_BUILD)
        L"Start MK500 WM5 A4?\r\n\r\nCE5 stops; save its RAM files first.\r\nFlash firmware is kept. Power cycle returns to CE5.\r\n\r\nCalibrate five crosses. Then open Start / Programs / MK500 Hardware to test SD, sound and Enter.",
#elif defined(MK500_WM5_SYSTEM_BUILD)
        L"Start the MK500 WM5 A3 application/memory test?\r\n\r\nCE5 stops; unsaved RAM files are lost.\r\nFlash firmware is kept. Power cycle returns to CE5.\r\n\r\nCalibrate five crosses, then test Files, Internet, Calendar and MK500 Memory and Apps.",
#elif defined(MK500_WM5_TOUCH_BUILD)
        L"Start the MK500 WM5 A2 touchscreen test?\r\n\r\nCE5 stops; unsaved RAM files are lost.\r\nFlash firmware is kept. Power cycle returns to CE5.\r\n\r\nCalibrate five crosses. The WM5 desktop starts after calibration.",
#else
        L"Start the MK500 WM5 A1 display/startup test?\r\n\r\nCE5 stops; unsaved RAM files are lost.\r\nFlash firmware is kept. Power cycle returns to CE5.\r\n\r\nWM5 desktop boot is under test. Touch and Enter drivers are not included yet.",
#endif
        L"MK500 WM5 test", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) {
        Log(L"WM5BOOT: boot cancelled; CE5 kept running\r\n"); exitCode = 0; goto done;
    }
#endif
    Log(L"WM5BOOT: BOOT_ENTER; stopping CE5 and jumping to the RAM kernel\r\n");
    if (report != INVALID_HANDLE_VALUE) { FlushFileBuffers(report); CloseHandle(report); report = INVALID_HANDLE_VALUE; }
    CacheRangeFlush(NULL, 0, CACHE_SYNC_WRITEBACK | CACHE_SYNC_INSTRUCTIONS);
    /* The checked ARM trampoline is executable code copied into physical RAM. */
#pragma warning(push)
#pragma warning(disable: 4055)
    boot = (BOOT_FUNCTION)((BYTE *)control + CODE_OFFSET);
#pragma warning(pop)
    bootResult = boot(args);
    wsprintfW(error, L"CE5 page directory changed before the handoff (code %u). Boot was cancelled safely. Retry WM5BOOT.", bootResult);
done:
    if (*error) { Log(L"WM5BOOT FAILED: "); Log(error); Log(L"\r\n"); }
    Cleanup();
    if (privileged) { SetProcPermissions(oldPermissions); SetKMode(oldKernelMode); }
#ifndef MK500_LAB_AUTORUN
    if (*error) MessageBoxW(NULL, error, L"MK500 WM5 test", MB_OK | MB_ICONERROR);
    else if (checkOnly) MessageBoxW(NULL, L"Image and hardware checks passed. CE5 is still running. Details are in wm5check.log.", L"MK500 WM5 test", MB_OK);
#endif
    return exitCode;
}
