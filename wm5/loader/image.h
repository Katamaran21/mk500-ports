#ifndef MK500_IMAGE_H
#define MK500_IMAGE_H

typedef unsigned int U32;
typedef unsigned char U8;
#define MK500_IMAGE_VA 0x80070000u
#define MK500_IMAGE_PA 0xA0070000u
#define MK500_IMAGE_LIMIT 0x82070000u
#define MK500_KERNEL_VA 0x81500000u
#define MK500_ENTRY_VA 0x81550000u
#define MK500_MAX_RECORDS 1024u
#define MK500_MAX_BIN_BYTES (32u * 1024u * 1024u)
#define MK500_PAGE_BYTES 4096u
#define MK500_MAX_IMAGE_PAGES (MK500_MAX_BIN_BYTES / MK500_PAGE_BYTES)
#define MK500_MAX_PAGE_MOVES (MK500_MAX_IMAGE_PAGES + MK500_MAX_IMAGE_PAGES / 2u)

typedef struct BIN_RECORD { U32 address, bytes, checksum, fileOffset; } BIN_RECORD;
typedef struct BIN_IMAGE {
    U32 base, span, entry, count;
    BIN_RECORD records[MK500_MAX_RECORDS];
} BIN_IMAGE;

typedef struct SHA256_CONTEXT {
    U32 state[8], bytes, used;
    U8 block[64];
} SHA256_CONTEXT;
typedef int (*BIN_READER)(void *context, U8 *output, U32 bytes);
typedef struct RAM_MOVE { U32 source, destination, bytes; } RAM_MOVE;

const char *ParseBinHeader(const U8 header[15], U32 bytes, BIN_IMAGE *image);
const char *ParseBin(const U8 *data, U32 bytes, BIN_IMAGE *image);
const char *LoadBinStream(BIN_READER reader, void *context, U32 bytes,
                         U8 *flat, U32 capacity, BIN_IMAGE *image, U8 digest[32]);
void LoadFlat(const U8 *data, const BIN_IMAGE *image, U8 *flat);
const char *CheckRom(const U8 *flat, const BIN_IMAGE *image);
void Sha256(const U8 *data, U32 bytes, U8 digest[32]);
void Sha256Init(SHA256_CONTEXT *context);
void Sha256Update(SHA256_CONTEXT *context, const U8 *data, U32 bytes);
void Sha256Final(SHA256_CONTEXT *context, U8 digest[32]);
U32 SumBytes(const U8 *data, U32 bytes);
int BytesEqual(const U8 *left, const U8 *right, U32 bytes);
int RamAllocationSafe(U32 address, U32 bytes, U32 imageSpan);
const char *NormalizePinnedPages(const U32 *pfns, U32 count, U32 *physical, U32 *shift);
const char *BuildPageMovePlan(const U32 *physical, U32 pages, U32 imageSpan,
                             U32 control, U32 controlBytes, U32 scratch,
                             RAM_MOVE *moves, U32 capacity, U32 *count);

#endif
