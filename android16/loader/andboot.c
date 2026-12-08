#pragma warning(push)
#pragma warning(disable: 4115 4201 4214)
#include <windows.h>
#pragma warning(pop)
#include "pages.h"
#include "expected_kernel.h"

#ifndef MK500_BOOT_PATH_MESSAGE
#define MK500_BOOT_PATH_MESSAGE L"Run from \\Storage Card\\ANDROID16_RUN. The loader writes its log only to SD."
#define MK500_BOOT_LOG_HEADER L"ANDBOOT A3: Symbol MK500 / PXA270 / CE5 -> Linux SD launch\r\n"
#define MK500_BOOT_IMAGE_KIND L"image_kind=Linux hardware bring-up; Android framework not included\r\n"
#define MK500_BOOT_CONFIRM_MESSAGE L"Start the Linux screen/touch/SD test?\r\n\r\nThe current CE5 RAM session ends.\r\nFactory firmware stays unchanged. Reset returns to CE5.\r\n\r\nThis is preparation for Android 1.6; its desktop is not in this test."
#endif

#ifndef PAGE_PHYSICAL
#define PAGE_PHYSICAL 0x400
#endif
#define CONTROL_BYTES 0x20000u
#define CODE_OFFSET 0x4000u
#define ARGS_OFFSET 0x5000u
#define HANDOFF_OFFSET 0x5100u
#define ATAGS_OFFSET 0x5200u
#define MOVES_OFFSET 0x6000u
#define SCRATCH_OFFSET 0x1C000u

extern BOOL WINAPI SetKMode(BOOL);
extern DWORD WINAPI SetProcPermissions(DWORD);
extern LPVOID WINAPI AllocPhysMem(DWORD, DWORD, DWORD, DWORD, DWORD *);
extern BOOL WINAPI FreePhysMem(LPVOID);
extern BOOL WINAPI LockPages(LPVOID, DWORD, DWORD *, DWORD);
extern BOOL WINAPI UnlockPages(LPVOID, DWORD);
extern BOOL WINAPI VirtualCopy(LPVOID, LPVOID, DWORD, DWORD);
extern void WINAPI CacheRangeFlush(LPVOID, DWORD, DWORD);
extern DWORD MK500ReadCpsr(void);
extern void MK500ReadCpu(DWORD *);
extern const BYTE MK500LinuxTrampolineBegin[], MK500LinuxTrampolineEnd[];

typedef struct BOOT_ARGS {
    DWORD unused, destinationPA, bytes, entryPA;
    DWORD controlPA, newTTBR, codePA, stackPA;
    DWORD handoffPA, atagsBytes, sourceL1VA, expectedTTBR;
    DWORD checksum, controlVA, argsPA, movesPA, moveCount;
    DWORD atagsSourcePA, atagsPA, machineId;
} BOOT_ARGS;
typedef DWORD (*BOOT_FUNCTION)(BOOT_ARGS *);
typedef char BootArgsSize[(sizeof(BOOT_ARGS) == 80) ? 1 : -1];
typedef char HandoffSize[(sizeof(struct mk500_linux_handoff) == 80) ? 1 : -1];
typedef char MovesFit[(MOVES_OFFSET + LINUX_MAX_MOVES * sizeof(RAM_MOVE) <= SCRATCH_OFFSET) ? 1 : -1];

static HANDLE report = INVALID_HANDLE_VALUE;
static WCHAR imagePath[MAX_PATH], reportPath[MAX_PATH];
static LPVOID stage, control, sourceL1, lcdMap, clockMap;
static DWORD stageBytes, lockedBytes, controlPA;
static U32 moveCount;
static U32 physical[LINUX_MAX_PAGES];
static struct mk500_linux_handoff handoff;

static void Log(const WCHAR *s)
{
    CHAR line[768]; DWORD n = 0, written;
    OutputDebugStringW(s);
    while (s[n] && n < sizeof(line)) { line[n] = s[n] < 128 ? (CHAR)s[n] : '?'; ++n; }
    if (report != INVALID_HANDLE_VALUE) WriteFile(report, line, n, &written, NULL);
}
static void LogValue(const WCHAR *s, DWORD v)
{
    WCHAR line[256]; wsprintfW(line, L"%s=%u (0x%08X)\r\n", s, v, v); Log(line);
}
static BOOL Fail(WCHAR *error, const WCHAR *s) { lstrcpyW(error, s); return FALSE; }
static BOOL Reason(WCHAR *error, const char *s)
{
    MultiByteToWideChar(CP_ACP, 0, s, -1, error, 512); return FALSE;
}
static LPVOID Map(DWORD pa, DWORD bytes)
{
    LPVOID va = VirtualAlloc(NULL, bytes, MEM_RESERVE, PAGE_NOACCESS);
    if (va && !VirtualCopy(va, (LPVOID)(pa >> 8), bytes,
                          PAGE_PHYSICAL | PAGE_READWRITE | PAGE_NOCACHE)) {
        VirtualFree(va, 0, MEM_RELEASE); va = NULL;
    }
    return va;
}

static BOOL Paths(void)
{
    WCHAR root[64]; DWORD n, i, dir = 0, rootEnd = 0;
    n = GetModuleFileNameW(NULL, imagePath, MAX_PATH);
    if (!n || n >= MAX_PATH || imagePath[0] != L'\\') return FALSE;
    for (i = 1; i < n; i++) {
        if (imagePath[i] == L'\\') { if (!rootEnd) rootEnd = i; dir = i + 1; }
    }
    if (!rootEnd || rootEnd >= 64 || dir + 24 >= MAX_PATH) return FALSE;
    for (i = 0; i < rootEnd; i++) root[i] = imagePath[i]; root[i] = 0;
    /* Logs may be written only to a removable SD directory, never to Flash. */
    if (lstrcmpiW(root, L"\\Storage Card") && lstrcmpiW(root, L"\\SD Card") &&
        lstrcmpiW(root, L"\\SDMMC") && lstrcmpiW(root, L"\\SDMemory")) return FALSE;
#ifdef MK500_ANDROID_INIT_STAGE
    imagePath[dir-1] = 0;
    if (lstrcmpiW(imagePath + rootEnd + 1, MK500_BOOT_KIT_NAME)) return FALSE;
    imagePath[dir-1] = L'\\';
#endif
    for (i = 0; i < dir; i++) reportPath[i] = imagePath[i];
    lstrcpyW(imagePath + dir, L"kernel.zImage");
    lstrcpyW(reportPath + dir, L"andboot.log");
    return TRUE;
}

#ifdef MK500_ANDROID_INIT_STAGE
static BOOL FilesystemImages(WCHAR *error)
{
    WCHAR path[MAX_PATH]; HANDLE file; DWORD i,dir=0,bytes,high,read;
    BYTE header[2048];
    lstrcpyW(path,imagePath);
    for(i=0;path[i];i++) if(path[i]==L'\\') dir=i+1;
    for(i=0;i<2;i++) {
        lstrcpyW(path+dir,i?L"data.ext2":L"system.ext2");
        file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
        if(file==INVALID_HANDLE_VALUE) return Fail(error,i?L"data.ext2 is missing next to ANDROID.EXE.":L"system.ext2 is missing next to ANDROID.EXE.");
        high=0;bytes=GetFileSize(file,&high);
        if(high || bytes!=(i?MK500_EXPECTED_DATA_BYTES:MK500_EXPECTED_SYSTEM_BYTES) ||
           !ReadFile(file,header,sizeof(header),&read,NULL) || read!=sizeof(header) || header[1080]!=0x53 || header[1081]!=0xef) {
            CloseHandle(file);return Fail(error,L"An SD ext2 image has an unexpected size or header.");
        }
        CloseHandle(file);LogValue(i?L"data_image_bytes":L"system_image_bytes",bytes);
    }
    Log(L"SD ext2 image file sizes and superblock signatures checked\r\n");
    return TRUE;
}
#endif

static BOOL Hardware(DWORD cpu[6], WCHAR *error)
{
    volatile DWORD *lcd, *clock; DWORD i, sum = 0;
    MK500ReadCpu(cpu);
    LogValue(L"CPSR", cpu[0]); LogValue(L"CPUID", cpu[1]);
    LogValue(L"SCTLR", cpu[2]); LogValue(L"TTBR", cpu[3]);
    LogValue(L"DACR", cpu[4]); LogValue(L"FCSE_PID", cpu[5]);
    if ((cpu[1] & 0xfffffff0u) != 0x69054110u || !(cpu[2] & 1))
        return Fail(error, L"Expected PXA270 with the factory CE5 MMU enabled.");
    cpu[3] &= ~0x3fffu;
    if (cpu[3] < MK500_RAM_BASE || cpu[3] > MK500_RAM_BASE + MK500_RAM_SIZE - 0x4000u)
        return Fail(error, L"CE5 page directory is outside 64 MiB RAM.");
    sourceL1 = Map(cpu[3], 0x4000);
    lcdMap = Map(0x44000000, 0x1000); clockMap = Map(0x41300000, 0x1000);
    if (!sourceL1 || !lcdMap || !clockMap)
        return Fail(error, L"Cannot map RAM page directory or LCD/clock registers.");
    if ((((volatile DWORD *)sourceL1)[0x8c0] & 0xfff00003u) != 0xa0000002u)
        return Fail(error, L"Expected the MK500 CE5 RAM mapping 8C000000 -> A0000000.");
    lcd = (volatile DWORD *)lcdMap; clock = (volatile DWORD *)clockMap;
    ZeroMemory(&handoff, sizeof(handoff));
    handoff.magic = MK500_LINUX_MAGIC; handoff.version = MK500_LINUX_VERSION;
    handoff.bytes = sizeof(handoff); handoff.cpuid = cpu[1];
    handoff.cccr = clock[0]; handoff.cken = clock[1];
    LogValue(L"CCCR", clock[0]); LogValue(L"CKEN", clock[1]);
    for (i = 0; i < 6; i++) {
        WCHAR label[32]; handoff.lccr[i] = lcd[i];
        wsprintfW(label, L"LCCR%u", i); LogValue(label, handoff.lccr[i]);
    }
    if (!(lcd[0] & 1) || (lcd[0] & ((1u<<2)|(1u<<22))) ||
        (lcd[1] & 1023) != 319 || (lcd[2] & 1023) != 239 ||
        ((lcd[3] >> 24) & 7) != 4 || (lcd[3] & (1u<<29)))
        return Fail(error, L"The active LCD must be the stock 320x240 RGB565 panel.");
    handoff.width = 320; handoff.height = 240; handoff.stride = 640;
    handoff.framebuffer = MK500_LINUX_FB; handoff.framebuffer_bytes = MK500_LINUX_FB_BYTES;
    for (i = 0; i < sizeof(handoff)/4; i++) sum += ((DWORD *)&handoff)[i];
    handoff.checksum = 0u - sum;
    return TRUE;
}

static LPVOID AllocateControl(void)
{
    LPVOID held[256], result = NULL; DWORD count = 0, pa;
    while (count < 256) {
        LPVOID va = AllocPhysMem(CONTROL_BYTES, PAGE_READWRITE | PAGE_NOCACHE, 0x3fffu, 0, &pa);
        if (!va) break;
        if (LinuxControlSafe(pa, CONTROL_BYTES)) { result = va; controlPA = pa; break; }
        if (count < 4 || !(count & 15)) LogValue(L"skipped_control_PA", pa);
        held[count++] = va;
    }
    while (count) FreePhysMem(held[--count]);
    return result;
}

static BOOL Kernel(WCHAR *error)
{
    HANDLE file; DWORD bytes, high = 0, pos, read, pages;
    U32 shift;
    U8 digest[32]; SHA256_CONTEXT hash; const char *reason; BOOL okay = FALSE;
    file = CreateFileW(imagePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return Fail(error, L"kernel.zImage is missing next to ANDROID.EXE.");
    bytes = GetFileSize(file, &high);
    if (high || bytes != MK500_EXPECTED_KERNEL_BYTES || bytes < 64 || bytes > LINUX_MAX_BYTES) {
        Fail(error, L"kernel.zImage size does not match this loader."); goto done;
    }
    control = AllocateControl();
    if (!control) { Fail(error, L"Cannot allocate the 128 KiB control block outside kernel RAM."); goto done; }
    ZeroMemory(control, CONTROL_BYTES); LogValue(L"control_PA", controlPA);
    stageBytes = (bytes + 4095u) & ~4095u; pages = stageBytes / 4096u;
    stage = VirtualAlloc(NULL, stageBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!stage) { LogValue(L"VirtualAlloc_error", GetLastError()); Fail(error, L"Insufficient CE5 RAM for zImage."); goto done; }
    LogValue(L"staging_bytes", stageBytes);
    while (lockedBytes < stageBytes) {
        DWORD chunk = stageBytes - lockedBytes;
        if (chunk > 0x100000u) chunk = 0x100000u;
        if (!LockPages((BYTE *)stage + lockedBytes, chunk, (DWORD *)(physical + lockedBytes / 4096u), 1u)) {
            LogValue(L"LockPages_error", GetLastError()); Fail(error, L"Cannot pin zImage pages."); goto done;
        }
        lockedBytes += chunk;
    }
    LogValue(L"first_raw_PFN", physical[0]);
    reason = NormalizePinnedPages(physical, pages, physical, &shift);
    if (reason) { Reason(error, reason); goto done; }
    LogValue(L"PFN_shift", shift);
    reason = LinuxPagePlan(physical, pages, bytes, controlPA, CONTROL_BYTES, controlPA + SCRATCH_OFFSET,
                          (RAM_MOVE *)((BYTE *)control + MOVES_OFFSET), LINUX_MAX_MOVES, &moveCount);
    if (reason) { Reason(error, reason); goto done; }
    Sha256Init(&hash);
    for (pos = 0; pos < bytes; pos += read) {
        DWORD chunk = bytes - pos;
        if (chunk > 0x10000u) chunk = 0x10000u;
        if (!ReadFile(file, (BYTE *)stage + pos, chunk, &read, NULL) || read != chunk) {
            Fail(error, L"SD read failed while loading zImage."); goto done;
        }
        Sha256Update(&hash, (BYTE *)stage + pos, read);
    }
    Sha256Final(&hash, digest);
    if (!BytesEqual(digest, mk500ExpectedKernelSha256, 32)) { Fail(error, L"zImage SHA256 mismatch."); goto done; }
    if (((DWORD *)stage)[9] != 0x016f2818u) { Fail(error, L"Missing ARM Linux zImage header."); goto done; }
    ZeroMemory((BYTE *)stage + bytes, stageBytes - bytes);
    LogValue(L"kernel_bytes", bytes); LogValue(L"page_moves", moveCount);
    okay = TRUE;
done:
    CloseHandle(file); return okay;
}

static DWORD Atags(DWORD *to)
{
    static const char command[] = "console=tty0 mem=62M root=/dev/ram0 rw init=/init loglevel=7 panic=0 androidboot.hardware=mk500";
    DWORD *start = to; DWORD bytes, i;
    *to++ = 5; *to++ = 0x54410001; *to++ = 1; *to++ = 4096; *to++ = 0;
    *to++ = 4; *to++ = 0x54410002; *to++ = MK500_LINUX_RAM_SIZE; *to++ = MK500_RAM_BASE;
    bytes = (sizeof(command) + 3u) & ~3u;
    *to++ = 2 + bytes/4; *to++ = 0x54410009;
    for (i = 0; i < sizeof(command); i++) ((BYTE *)to)[i] = command[i];
    to += bytes/4; *to++ = 0; *to++ = 0;
    return (DWORD)((BYTE *)to - (BYTE *)start);
}

static void Cleanup(void)
{
    while (lockedBytes) {
        DWORD n = lockedBytes & 0xfffffu; if (!n) n = 0x100000u;
        lockedBytes -= n; UnlockPages((BYTE *)stage + lockedBytes, n);
    }
    if (stage) VirtualFree(stage, 0, MEM_RELEASE);
    if (control) FreePhysMem(control);
    if (sourceL1) VirtualFree(sourceL1, 0, MEM_RELEASE);
    if (lcdMap) VirtualFree(lcdMap, 0, MEM_RELEASE);
    if (clockMap) VirtualFree(clockMap, 0, MEM_RELEASE);
    if (report != INVALID_HANDLE_VALUE) { FlushFileBuffers(report); CloseHandle(report); }
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    OSVERSIONINFOW version; MEMORYSTATUS memory; BOOT_ARGS *args;
    DWORD cpu[6], oldPermissions = 0, codeBytes, result, exitCode = 1;
    BOOL oldKernel = FALSE, privileged = FALSE, checkOnly = FALSE;
    WCHAR error[512] = {0}; BOOT_FUNCTION boot;
    (void)instance; (void)previous; (void)show;
    while (*command == L' ' || *command == L'\t') ++command;
    if (*command && lstrcmpiW(command, L"/check") && lstrcmpiW(command, L"/boot")) {
        MessageBoxW(NULL, L"Use ANDROID.EXE, /check, or /boot.", L"MK500 SD boot", MB_OK); return 1;
    }
    checkOnly = !lstrcmpiW(command, L"/check");
#ifdef MK500_CHECK_ONLY
    checkOnly = TRUE;
#endif
    if (!Paths()) {
        MessageBoxW(NULL, MK500_BOOT_PATH_MESSAGE, L"MK500 SD boot", MB_OK); return 1;
    }
    report = CreateFileW(reportPath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    Log(MK500_BOOT_LOG_HEADER);
    Log(MK500_BOOT_IMAGE_KIND);
    Log(L"storage_policy=SD files only; no Flash/FMD/MTD/registry APIs\r\n");
    ZeroMemory(&version, sizeof(version)); version.dwOSVersionInfoSize = sizeof(version);
    if (!GetVersionExW(&version) || version.dwMajorVersion != 5 ||
        GetSystemMetrics(SM_CXSCREEN) != 320 || GetSystemMetrics(SM_CYSCREEN) != 240) {
        Fail(error, L"Run on the real MK500 in factory Windows CE5, 320x240."); goto done;
    }
    LogValue(L"OS_major", version.dwMajorVersion); LogValue(L"OS_build", version.dwBuildNumber);
    ZeroMemory(&memory, sizeof(memory)); memory.dwLength = sizeof(memory); GlobalMemoryStatus(&memory);
    LogValue(L"CE5_free_RAM", memory.dwAvailPhys);
#ifdef MK500_ANDROID_INIT_STAGE
    if (!FilesystemImages(error)) goto done;
#endif
    oldKernel = SetKMode(TRUE);
    if ((MK500ReadCpsr() & 31) != 31 && (MK500ReadCpsr() & 31) != 19) {
        Fail(error, L"CE5 did not grant privileged ARM execution."); goto done;
    }
    privileged = TRUE; oldPermissions = SetProcPermissions(0xffffffffu);
    if (!Hardware(cpu, error) || !Kernel(error)) goto done;
    codeBytes = (DWORD)(MK500LinuxTrampolineEnd - MK500LinuxTrampolineBegin);
    if (!codeBytes || codeBytes > ARGS_OFFSET - CODE_OFFSET) { Fail(error, L"Trampoline layout error."); goto done; }
    CopyMemory((BYTE *)control + CODE_OFFSET, MK500LinuxTrampolineBegin, codeBytes);
    CopyMemory((BYTE *)control + HANDOFF_OFFSET, &handoff, sizeof(handoff));
    args = (BOOT_ARGS *)((BYTE *)control + ARGS_OFFSET);
    args->destinationPA = args->entryPA = MK500_ZIMAGE_PA; args->bytes = MK500_EXPECTED_KERNEL_BYTES;
    args->controlPA = args->newTTBR = controlPA; args->codePA = controlPA + CODE_OFFSET;
    args->stackPA = controlPA + CONTROL_BYTES - 0x100u; args->handoffPA = controlPA + HANDOFF_OFFSET;
    args->sourceL1VA = (DWORD)sourceL1; args->expectedTTBR = cpu[3];
    args->checksum = SumBytes((U8 *)stage, MK500_EXPECTED_KERNEL_BYTES);
    args->controlVA = (DWORD)control; args->argsPA = controlPA + ARGS_OFFSET;
    args->movesPA = controlPA + MOVES_OFFSET; args->moveCount = moveCount;
    args->atagsSourcePA = controlPA + ATAGS_OFFSET; args->atagsPA = MK500_ATAGS_PA;
    args->atagsBytes = Atags((DWORD *)((BYTE *)control + ATAGS_OFFSET)); args->machineId = MK500_MACHINE_ID;
    LogValue(L"kernel_PA", args->entryPA); LogValue(L"ATAGS_PA", args->atagsPA);
    LogValue(L"machine_id", args->machineId); LogValue(L"trampoline_bytes", codeBytes);
    Log(L"CHECK_OK: kernel hash, pinned RAM, relocation, CPU and LCD verified; CE5 is running\r\n");
    if (report != INVALID_HANDLE_VALUE) FlushFileBuffers(report);
    if (checkOnly) { exitCode = 0; goto done; }
    if (MessageBoxW(NULL, MK500_BOOT_CONFIRM_MESSAGE,
                    L"MK500 SD boot", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) {
        Log(L"BOOT_CANCELLED; CE5 kept running\r\n"); exitCode = 0; goto done;
    }
    Log(L"BOOT_ENTER: stopping CE5, Linux zImage in RAM; internal Flash untouched\r\n");
    if (report != INVALID_HANDLE_VALUE) { FlushFileBuffers(report); CloseHandle(report); report = INVALID_HANDLE_VALUE; }
    CacheRangeFlush(NULL, 0, 3);
#pragma warning(push)
#pragma warning(disable: 4055)
    boot = (BOOT_FUNCTION)((BYTE *)control + CODE_OFFSET);
#pragma warning(pop)
    result = boot(args); wsprintfW(error, L"CE5 TTBR changed before handoff (code %u). CE5 remains running; retry.", result);
done:
    if (*error) { Log(L"ANDBOOT FAILED: "); Log(error); Log(L"\r\n"); }
    Cleanup();
    if (privileged) { SetProcPermissions(oldPermissions); SetKMode(oldKernel); }
    if (*error) MessageBoxW(NULL, error, L"MK500 SD boot", MB_OK | MB_ICONERROR);
    else if (checkOnly) MessageBoxW(NULL, L"Checks passed. CE5 is still running. See andboot.log on SD.", L"MK500 SD boot", MB_OK);
    return (int)exitCode;
}
