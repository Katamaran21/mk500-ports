#ifndef MK500_LINUX_PAGES_H
#define MK500_LINUX_PAGES_H
#include "image.h"
#include "mk500_linux.h"
#define LINUX_MAX_BYTES (8u * 1024u * 1024u)
#define LINUX_MAX_PAGES (LINUX_MAX_BYTES / 4096u)
#define LINUX_MAX_MOVES (LINUX_MAX_PAGES + LINUX_MAX_PAGES / 2u)
int LinuxControlSafe(U32 address, U32 bytes);
const char *LinuxPagePlan(const U32 *physical, U32 pages, U32 bytes,
                         U32 control, U32 controlBytes, U32 scratch,
                         RAM_MOVE *moves, U32 capacity, U32 *count);
#endif
