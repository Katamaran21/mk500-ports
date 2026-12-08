#include "image.h"

static U32 Read32(const U8 *p)
{
    return (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[2] << 16) | ((U32)p[3] << 24);
}

U32 SumBytes(const U8 *data, U32 bytes)
{
    U32 sum = 0;
    while (bytes--) sum += *data++;
    return sum;
}

int BytesEqual(const U8 *left, const U8 *right, U32 bytes)
{
    while (bytes--) if (*left++ != *right++) return 0;
    return 1;
}

int RamAllocationSafe(U32 address, U32 bytes, U32 imageSpan)
{
    /* Keep the handoff/LCD reservations and target image out of control RAM. */
    if (!imageSpan || imageSpan > MK500_MAX_BIN_BYTES ||
        !bytes || address < 0xA0100000u || address >= 0xA4000000u ||
        bytes > 0xA4000000u - address) return 0;
    return address >= MK500_IMAGE_PA + imageSpan;
}

const char *NormalizePinnedPages(const U32 *pfns, U32 count, U32 *physical, U32 *shift)
{
    U32 i, value;
    if (!count || count > MK500_MAX_IMAGE_PAGES) return "Invalid pinned page count";
    /* ARM LockPages PFNs are byte physical addresses: PFN2PA(pfn) == pfn.
     * VirtualCopy with PAGE_PHYSICAL uses 256-byte units instead.
     * Also accept compact 8-/12-bit formats; validate every page in 64 MiB RAM. */
    if (pfns[0] >= 0xA0000000u && pfns[0] < 0xA4000000u) *shift = 0;
    else if (pfns[0] >= (0xA0000000u >> 8) && pfns[0] < (0xA4000000u >> 8)) *shift = 8;
    else if (pfns[0] >= (0xA0000000u >> 12) && pfns[0] < (0xA4000000u >> 12)) *shift = 12;
    else return "Unknown CE5 PFN format or pinned page outside installed RAM";
    for (i = 0; i < count; ++i) {
        if (pfns[i] > (0xFFFFFFFFu >> *shift)) return "Pinned physical page address wraps";
        value = pfns[i] << *shift;
        if ((value & 4095u) || value < 0xA0000000u || value > 0xA4000000u - 4096u)
            return "Pinned page is not aligned or is outside 64 MiB RAM";
        physical[i] = value;
    }
    return (const char *)0;
}

/* One loader thread uses this workspace. Keeping it static avoids a large
 * kernel-mode CE5 stack frame during page relocation planning. */
static U32 moveUsers[MK500_MAX_IMAGE_PAGES], moveSources[MK500_MAX_IMAGE_PAGES];
static U32 moveReady[MK500_MAX_IMAGE_PAGES];
static U8 moveDone[MK500_MAX_IMAGE_PAGES], moveSeen[16384];

const char *BuildPageMovePlan(const U32 *physical, U32 pages, U32 imageSpan,
                             U32 control, U32 controlBytes, U32 scratch,
                             RAM_MOVE *moves, U32 capacity, U32 *count)
{
    const U32 none = 0xFFFFFFFFu;
    U32 i, page, address, rounded, end, remaining, ready = 0, owner = 0xFFFFFFFFu;
    *count = 0;
    if (!imageSpan || imageSpan > MK500_MAX_BIN_BYTES) return "Invalid page-plan image span";
    rounded = (imageSpan + 4095u) & ~4095u;
    if (pages != rounded / 4096u || pages > MK500_MAX_IMAGE_PAGES)
        return "The pinned page array does not cover the image";
    if (controlBytes < 4096u || (control & 0x3FFFu) ||
        !RamAllocationSafe(control, controlBytes, rounded))
        return "Page-plan control block is not safe";
    if ((scratch & 4095u) || scratch < control || scratch > control + controlBytes - 4096u)
        return "Scratch page is not inside the control allocation";
    end = MK500_IMAGE_PA + rounded;
    for (i = 0; i < 16384; ++i) moveSeen[i] = 0;
    for (i = 0; i < pages; ++i) { moveUsers[i] = none; moveDone[i] = 0; }
    remaining = pages;
    for (i = 0; i < pages; ++i) {
        address = physical[i];
        if ((address & 4095u) || address < 0xA0000000u || address > 0xA4000000u - 4096u)
            return "Page-plan source is outside installed RAM";
        if (address >= control && address < control + controlBytes)
            return "A pinned image page overlaps the control allocation";
        page = (address - 0xA0000000u) / 4096u;
        if (moveSeen[page]) return "The pinned image contains aliased physical pages";
        moveSeen[page] = 1;
        moveSources[i] = address;
        if (address == MK500_IMAGE_PA + i * 4096u) { moveDone[i] = 1; --remaining; }
        else if (address >= MK500_IMAGE_PA && address < end)
            moveUsers[(address - MK500_IMAGE_PA) / 4096u] = i;
    }
    for (i = 0; i < pages; ++i)
        if (!moveDone[i] && moveUsers[i] == none) moveReady[ready++] = i;
    while (remaining) {
        if (!ready) {
            /* Break one cycle by saving its next source in the control block.
             * The scratch owner must finish before another cycle reuses it. */
            if (owner != none) return "Page relocation left a live scratch owner";
            for (i = 0; i < pages && moveDone[i]; ++i) {}
            if (i == pages || moveSources[i] < MK500_IMAGE_PA || moveSources[i] >= end)
                return "Invalid page relocation dependency";
            if (*count == capacity) return "Page move table is too small";
            moves[*count].source = moveSources[i]; moves[*count].destination = scratch;
            moves[(*count)++].bytes = 4096;
            page = (moveSources[i] - MK500_IMAGE_PA) / 4096u;
            moveUsers[page] = none;
            moveSources[i] = scratch; owner = i;
            if (!moveDone[page]) moveReady[ready++] = page;
            continue;
        }
        i = moveReady[--ready];
        if (moveDone[i]) return "Duplicate ready page in relocation plan";
        if (*count == capacity) return "Page move table is too small";
        address = moveSources[i];
        moves[*count].source = address;
        moves[*count].destination = MK500_IMAGE_PA + i * 4096u;
        moves[(*count)++].bytes = 4096;
        moveDone[i] = 1; --remaining;
        if (address == scratch) owner = none;
        else if (address >= MK500_IMAGE_PA && address < end) {
            page = (address - MK500_IMAGE_PA) / 4096u;
            moveUsers[page] = none;
            if (!moveDone[page]) moveReady[ready++] = page;
        }
    }
    return owner == none ? (const char *)0 : "Page relocation did not consume the scratch page";
}

const char *ParseBinHeader(const U8 data[15], U32 bytes, BIN_IMAGE *image)
{
    static const U8 signature[7] = {'B','0','0','0','F','F',10};
    if (bytes < 27 || bytes > MK500_MAX_BIN_BYTES || !BytesEqual(data, signature, 7))
        return "Invalid B000FF signature or file size";
    image->base = Read32(data + 7);
    image->span = Read32(data + 11);
    image->count = 0;
    if (image->base != MK500_IMAGE_VA || image->span < 0x2000u ||
        image->span > MK500_IMAGE_LIMIT - image->base)
        return "Image range is outside the MK500 RAM image area";
    return (const char *)0;
}

static const char *CheckEntry(const BIN_IMAGE *image)
{
    U32 n;
    if (!image->count || image->entry != MK500_ENTRY_VA || (image->entry & 3u))
        return "Unexpected MK500 WM5 kernel entry point";
    for (n = 0; n < image->count; ++n)
        if (image->records[n].bytes >= 4u && image->entry >= image->records[n].address &&
            image->entry - image->records[n].address <= image->records[n].bytes - 4u)
            return (const char *)0;
    return "The entry instruction is not in a loaded record";
}

const char *ParseBin(const U8 *data, U32 bytes, BIN_IMAGE *image)
{
    U32 cursor = 15, address, count, checksum, end, n, j;
    const char *reason = ParseBinHeader(data, bytes, image);
    if (reason) return reason;
    end = image->base + image->span;
    for (;;) {
        if (cursor > bytes || bytes - cursor < 12) return "Truncated BIN record header";
        address = Read32(data + cursor);
        count = Read32(data + cursor + 4);
        checksum = Read32(data + cursor + 8);
        cursor += 12;
        if (!address) {
            if (checksum || cursor != bytes) return "Invalid BIN terminator or trailing bytes";
            image->entry = count;
            break;
        }
        if (!count || address < image->base || address >= end || count > end - address)
            return "A BIN record targets memory outside the RAM image";
        if (count > bytes - cursor) return "Truncated BIN record data";
        if (image->count == MK500_MAX_RECORDS) return "Too many BIN records";
        for (j = 0; j < image->count; ++j) {
            BIN_RECORD *previous = &image->records[j];
            if (address < previous->address + previous->bytes && previous->address < address + count)
                return "BIN records overlap";
        }
        if (SumBytes(data + cursor, count) != checksum) return "BIN record checksum mismatch";
        n = image->count++;
        image->records[n].address = address;
        image->records[n].bytes = count;
        image->records[n].checksum = checksum;
        image->records[n].fileOffset = cursor;
        cursor += count;
    }
    return CheckEntry(image);
}

const char *LoadBinStream(BIN_READER reader, void *context, U32 bytes,
                         U8 *flat, U32 capacity, BIN_IMAGE *image, U8 digest[32])
{
    U8 header[15];
    SHA256_CONTEXT hash;
    U32 cursor = 15, address, count, checksum, end, n, j, offset, chunk, actual;
    const char *reason;
    if (bytes < 27 || bytes > MK500_MAX_BIN_BYTES || !reader(context, header, 15))
        return "Invalid BIN stream size or header read";
    reason = ParseBinHeader(header, bytes, image);
    if (reason) return reason;
    if (image->span > capacity) return "BIN stream exceeds the staging allocation";
    Sha256Init(&hash);
    Sha256Update(&hash, header, 15);
    for (n = 0; n < image->span; ++n) flat[n] = 0;
    end = image->base + image->span;
    for (;;) {
        if (cursor > bytes || bytes - cursor < 12 || !reader(context, header, 12))
            return "Truncated BIN record header";
        Sha256Update(&hash, header, 12);
        address = Read32(header); count = Read32(header + 4); checksum = Read32(header + 8);
        cursor += 12;
        if (!address) {
            if (checksum || cursor != bytes) return "Invalid BIN terminator or trailing bytes";
            image->entry = count;
            break;
        }
        if (!count || address < image->base || address >= end || count > end - address)
            return "A BIN record targets memory outside the RAM image";
        if (count > bytes - cursor) return "Truncated BIN record data";
        if (image->count == MK500_MAX_RECORDS) return "Too many BIN records";
        for (j = 0; j < image->count; ++j) {
            const BIN_RECORD *previous = &image->records[j];
            if (address < previous->address + previous->bytes && previous->address < address + count)
                return "BIN records overlap";
        }
        n = image->count++;
        image->records[n].address = address; image->records[n].bytes = count;
        image->records[n].checksum = checksum; image->records[n].fileOffset = cursor;
        actual = offset = 0;
        while (offset < count) {
            U8 *to = flat + address - image->base + offset;
            chunk = count - offset;
            if (chunk > 65536u) chunk = 65536u;
            if (!reader(context, to, chunk)) return "Truncated BIN record data";
            Sha256Update(&hash, to, chunk);
            actual += SumBytes(to, chunk);
            offset += chunk;
        }
        if (actual != checksum) return "BIN record checksum mismatch";
        cursor += count;
    }
    reason = CheckEntry(image);
    if (reason) return reason;
    Sha256Final(&hash, digest);
    return (const char *)0;
}

void LoadFlat(const U8 *data, const BIN_IMAGE *image, U8 *flat)
{
    U32 i, j;
    for (i = 0; i < image->span; ++i) flat[i] = 0;
    for (i = 0; i < image->count; ++i) {
        const BIN_RECORD *r = &image->records[i];
        U8 *to = flat + r->address - image->base;
        const U8 *from = data + r->fileOffset;
        for (j = 0; j < r->bytes; ++j) to[j] = from[j];
    }
}

static int RomRange(U32 va, U32 bytes, const BIN_IMAGE *image)
{
    return va >= image->base && va - image->base <= image->span &&
           bytes <= image->span - (va - image->base);
}

static int RomNameIs(const U8 *flat, U32 nameVA, const char *expected, const BIN_IMAGE *image)
{
    U32 n = 0;
    U8 ch, wanted;
    while (n < 128u) {
        if (!RomRange(nameVA + n, 1, image)) return 0;
        ch = flat[nameVA + n - image->base]; wanted = (U8)expected[n];
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (ch != wanted) return 0;
        if (!ch) return 1;
        ++n;
    }
    return 0;
}

const char *CheckRom(const U8 *flat, const BIN_IMAGE *image)
{
    U32 hdrVA, hdr, count, ramStart, ramFree, ramEnd, i, e32, found = 0;
    if (Read32(flat + 0x40) != 0x43454345u) return "Missing CE ROM signature";
    hdrVA = Read32(flat + 0x44);
    if (!RomRange(hdrVA, 84, image)) return "ROMHDR is outside the loaded image";
    hdr = hdrVA - image->base;
    count = Read32(flat + hdr + 16);
    ramStart = Read32(flat + hdr + 20);
    ramFree = Read32(flat + hdr + 24);
    ramEnd = Read32(flat + hdr + 28);
    if (Read32(flat + hdr + 8) != image->base ||
        Read32(flat + hdr + 12) != image->base + image->span ||
        flat[hdr + 68] != 0xC2 || flat[hdr + 69] != 1 ||
        ramStart != 0x814A0000u || ramStart > ramFree || ramFree < image->base + image->span ||
        ramFree >= ramEnd || ramEnd != 0x84000000u)
        return "ROMHDR is not the adapted WM5 image for 64 MiB MK500 RAM";
    if (!count || count > 1024u || !RomRange(hdrVA + 84, count * 32u, image))
        return "Invalid ROM module table";
    for (i = 0; i < count; ++i) {
        U32 toc = hdr + 84 + i * 32u;
        U32 name = Read32(flat + toc + 16);
        if (RomNameIs(flat, name, "nk.exe", image)) {
            e32 = Read32(flat + toc + 20);
            if (!RomRange(e32, 16, image)) return "Invalid kernel E32 header";
            e32 -= image->base;
            if (flat[e32 + 12] != 5 || flat[e32 + 13] || flat[e32 + 14] || flat[e32 + 15] ||
                Read32(flat + e32 + 8) + Read32(flat + e32 + 4) != image->entry ||
                Read32(flat + toc + 28) != MK500_KERNEL_VA)
                return "nk.exe is not the rebuilt MK500 CE5 kernel";
            found |= 1;
        }
        if (RomNameIs(flat, name, "gwes.exe", image)) found |= 2;
        if (RomNameIs(flat, name, "filesys.exe", image)) found |= 4;
        if (RomNameIs(flat, name, "shell32.exe", image)) found |= 8;
        if (RomNameIs(flat, name, "coredll.dll", image)) found |= 16;
        if (RomNameIs(flat, name, "DeviceEmulator_lcd.dll", image) ||
            RomNameIs(flat, name, "smflash.dll", image) ||
            RomNameIs(flat, name, "emulserv.dll", image)) return "SDK hardware driver is still exposed";
    }
    return found == 31u ? (const char *)0 : "Required CE5 kernel or WM5 system component is missing";
}

static U32 Rotate(U32 x, U32 n) { return (x >> n) | (x << (32u - n)); }
static const U32 shaK[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static void ShaBlock(const U8 *block, U32 *h)
{
    U32 w[64], a, b, c, d, e, f, g, v, t1, t2, i;
    for (i = 0; i < 16; ++i) w[i] = ((U32)block[i*4] << 24) | ((U32)block[i*4+1] << 16) |
        ((U32)block[i*4+2] << 8) | block[i*4+3];
    for (i = 16; i < 64; ++i) w[i] = w[i-16] + (Rotate(w[i-15],7)^Rotate(w[i-15],18)^(w[i-15]>>3)) +
        w[i-7] + (Rotate(w[i-2],17)^Rotate(w[i-2],19)^(w[i-2]>>10));
    a=h[0]; b=h[1]; c=h[2]; d=h[3]; e=h[4]; f=h[5]; g=h[6]; v=h[7];
    for (i = 0; i < 64; ++i) {
        t1=v+(Rotate(e,6)^Rotate(e,11)^Rotate(e,25))+((e&f)^((~e)&g))+shaK[i]+w[i];
        t2=(Rotate(a,2)^Rotate(a,13)^Rotate(a,22))+((a&b)^(a&c)^(b&c));
        v=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=v;
}

void Sha256Init(SHA256_CONTEXT *context)
{
    static const U32 initial[8] = {0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};
    U32 i;
    for (i = 0; i < 8; ++i) context->state[i] = initial[i];
    context->bytes = context->used = 0;
}

void Sha256Update(SHA256_CONTEXT *context, const U8 *data, U32 bytes)
{
    U32 chunk, i;
    context->bytes += bytes;
    while (bytes) {
        if (!context->used && bytes >= 64) {
            ShaBlock(data, context->state);
            data += 64; bytes -= 64;
            continue;
        }
        chunk = 64 - context->used;
        if (chunk > bytes) chunk = bytes;
        for (i = 0; i < chunk; ++i) context->block[context->used + i] = data[i];
        context->used += chunk; data += chunk; bytes -= chunk;
        if (context->used == 64) {
            ShaBlock(context->block, context->state);
            context->used = 0;
        }
    }
}

void Sha256Final(SHA256_CONTEXT *context, U8 digest[32])
{
    U32 i, bitsHigh = context->bytes >> 29, bitsLow = context->bytes << 3;
    U8 last[128];
    for (i = 0; i < 128; ++i) last[i] = 0;
    for (i = 0; i < context->used; ++i) last[i] = context->block[i];
    last[context->used] = 0x80;
    i = context->used < 56 ? 64u : 128u;
    last[i-8]=(U8)(bitsHigh>>24); last[i-7]=(U8)(bitsHigh>>16);
    last[i-6]=(U8)(bitsHigh>>8); last[i-5]=(U8)bitsHigh;
    last[i-4]=(U8)(bitsLow>>24); last[i-3]=(U8)(bitsLow>>16);
    last[i-2]=(U8)(bitsLow>>8); last[i-1]=(U8)bitsLow;
    ShaBlock(last, context->state); if (i == 128) ShaBlock(last + 64, context->state);
    for (i = 0; i < 8; ++i) {
        U32 word = context->state[i];
        digest[i*4]=(U8)(word>>24); digest[i*4+1]=(U8)(word>>16);
        digest[i*4+2]=(U8)(word>>8); digest[i*4+3]=(U8)word;
    }
}

void Sha256(const U8 *data, U32 bytes, U8 digest[32])
{
    SHA256_CONTEXT context;
    Sha256Init(&context);
    Sha256Update(&context, data, bytes);
    Sha256Final(&context, digest);
}
