/* Pinned-page relocation for a Linux zImage, independent of the CE6 ABI. */
#include "pages.h"

int LinuxControlSafe(U32 address, U32 bytes)
{
    return bytes && !(address & 0x3fffu) && address >= 0xA1000000u &&
           address < MK500_LINUX_HANDOFF && bytes <= MK500_LINUX_HANDOFF - address;
}

static U32 users[LINUX_MAX_PAGES], sources[LINUX_MAX_PAGES], readyPages[LINUX_MAX_PAGES];
static U8 done[LINUX_MAX_PAGES], seen[16384];

const char *LinuxPagePlan(const U32 *physical, U32 pages, U32 bytes,
                         U32 control, U32 controlBytes, U32 scratch,
                         RAM_MOVE *moves, U32 capacity, U32 *count)
{
    const U32 none = 0xffffffffu;
    U32 i, page, address, rounded, end, remaining, ready = 0, owner = none;
    *count = 0;
    if (!bytes || bytes > LINUX_MAX_BYTES) return "Invalid Linux image size";
    rounded = (bytes + 4095u) & ~4095u;
    if (pages != rounded / 4096u || pages > LINUX_MAX_PAGES)
        return "Pinned pages do not cover zImage";
    if (!LinuxControlSafe(control, controlBytes)) return "Unsafe Linux control allocation";
    if ((scratch & 4095u) || scratch < control || controlBytes < 4096u ||
        scratch > control + controlBytes - 4096u) return "Unsafe scratch page";
    end = MK500_ZIMAGE_PA + rounded;
    for (i = 0; i < 16384; ++i) seen[i] = 0;
    for (i = 0; i < pages; ++i) { users[i] = none; done[i] = 0; }
    remaining = pages;
    for (i = 0; i < pages; ++i) {
        address = physical[i];
        if ((address & 4095u) || address < MK500_RAM_BASE ||
            address > MK500_RAM_BASE + MK500_RAM_SIZE - 4096u)
            return "Pinned source is outside 64 MiB RAM";
        if (address >= control && address < control + controlBytes)
            return "Pinned source overlaps control allocation";
        page = (address - MK500_RAM_BASE) / 4096u;
        if (seen[page]) return "Aliased pinned physical pages";
        seen[page] = 1; sources[i] = address;
        if (address == MK500_ZIMAGE_PA + i * 4096u) { done[i] = 1; --remaining; }
        else if (address >= MK500_ZIMAGE_PA && address < end)
            users[(address - MK500_ZIMAGE_PA) / 4096u] = i;
    }
    for (i = 0; i < pages; ++i)
        if (!done[i] && users[i] == none) readyPages[ready++] = i;
    while (remaining) {
        if (!ready) {
            if (owner != none) return "Live scratch owner during cycle break";
            for (i = 0; i < pages && done[i]; ++i) {}
            if (i == pages || sources[i] < MK500_ZIMAGE_PA || sources[i] >= end)
                return "Invalid page dependency";
            if (*count == capacity) return "Linux move table too small";
            moves[*count].source = sources[i]; moves[*count].destination = scratch;
            moves[(*count)++].bytes = 4096;
            page = (sources[i] - MK500_ZIMAGE_PA) / 4096u;
            users[page] = none; sources[i] = scratch; owner = i;
            if (!done[page]) readyPages[ready++] = page;
            continue;
        }
        i = readyPages[--ready];
        if (done[i]) return "Duplicate ready page";
        if (*count == capacity) return "Linux move table too small";
        address = sources[i];
        moves[*count].source = address;
        moves[*count].destination = MK500_ZIMAGE_PA + i * 4096u;
        moves[(*count)++].bytes = 4096;
        done[i] = 1; --remaining;
        if (address == scratch) owner = none;
        else if (address >= MK500_ZIMAGE_PA && address < end) {
            page = (address - MK500_ZIMAGE_PA) / 4096u;
            users[page] = none;
            if (!done[page]) readyPages[ready++] = page;
        }
    }
    return owner == none ? (const char *)0 : "Unconsumed scratch page";
}
