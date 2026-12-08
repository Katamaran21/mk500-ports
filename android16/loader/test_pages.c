#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pages.h"
#include "expected_kernel.h"

static U32 physical[LINUX_MAX_PAGES];
static RAM_MOVE moves[LINUX_MAX_MOVES];
static U8 *memory;
static U32 cases;
#define CONTROL 0xA2000000u
#define CONTROL_BYTES 0x20000u
#define SCRATCH (CONTROL + 0x1C000u)
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr,"FAIL line %u: %s\n",__LINE__,#x); exit(1); } } while(0)

static U8 *pa(U32 address) { REQUIRE(address >= MK500_RAM_BASE && address < MK500_RAM_BASE + MK500_RAM_SIZE); return memory + address - MK500_RAM_BASE; }

static U32 run(U8 *flat, U32 bytes, U32 pages)
{
    U32 i, count; const char *error;
    memset(pa(CONTROL), 0x5d, CONTROL_BYTES);
    for(i=0;i<pages;i++) memcpy(pa(physical[i]),flat+i*4096u,4096);
    error=LinuxPagePlan(physical,pages,bytes,CONTROL,CONTROL_BYTES,SCRATCH,moves,LINUX_MAX_MOVES,&count);
    if(error) fprintf(stderr,"Planner: %s\n",error);
    REQUIRE(!error);
    for(i=0;i<count;i++) {
        REQUIRE(moves[i].bytes==4096);
        REQUIRE((moves[i].destination>=MK500_ZIMAGE_PA && moves[i].destination<MK500_ZIMAGE_PA+pages*4096u) || moves[i].destination==SCRATCH);
        memcpy(pa(moves[i].destination),pa(moves[i].source),4096);
    }
    REQUIRE(!memcmp(pa(MK500_ZIMAGE_PA),flat,bytes));
    for(i=0;i<CONTROL_BYTES;i++) if(i<0x1c000u || i>=0x1d000u) REQUIRE(pa(CONTROL)[i]==0x5d);
    cases++; return count;
}

int main(int argc, char **argv)
{
    U8 *flat,digest[32]; U32 i,j,n,bytes,pages,rounded,count,shift,seed=0x7132c5u;
    U32 header[7], normalized[4], pfns[4]; FILE *file;
    REQUIRE(argc==3);
    file=fopen(argv[1],"rb"); REQUIRE(file);
    bytes=MK500_EXPECTED_KERNEL_BYTES; rounded=(bytes+4095u)&~4095u; pages=rounded/4096u;
    flat=(U8 *)calloc(LINUX_MAX_PAGES,4096); memory=(U8 *)calloc(1,MK500_RAM_SIZE); REQUIRE(flat && memory);
    REQUIRE(fread(flat,1,bytes,file)==bytes); REQUIRE(fgetc(file)==EOF); fclose(file);
    Sha256(flat,bytes,digest); REQUIRE(BytesEqual(digest,mk500ExpectedKernelSha256,32));
    REQUIRE(((U32 *)flat)[9]==0x016f2818u);
    REQUIRE(LinuxControlSafe(CONTROL,CONTROL_BYTES));
    REQUIRE(!LinuxControlSafe(0xa0000000u,CONTROL_BYTES));
    REQUIRE(!LinuxControlSafe(MK500_LINUX_HANDOFF,CONTROL_BYTES));
    REQUIRE(!LinuxControlSafe(0xffff0000u,CONTROL_BYTES));
    REQUIRE(!LinuxControlSafe(CONTROL+1,CONTROL_BYTES));
    for(i=0;i<pages;i++) physical[i]=MK500_ZIMAGE_PA+i*4096;
    REQUIRE(run(flat,bytes,pages)==0); /* Identity relocation. */
    for(n=0;n<100;n++) {
        for(i=0;i<pages;i++) physical[i]=MK500_ZIMAGE_PA+i*4096;
        for(i=pages-1;i>0;i--) { U32 t; seed=seed*1664525u+1013904223u; j=seed%(i+1); t=physical[i]; physical[i]=physical[j]; physical[j]=t; }
        for(i=0;i<pages;i++) if((i+n)%5==0) physical[i]=0xA1000000u+i*4096;
        run(flat,bytes,pages);
    }
    /* Maximum capacity is a reversed permutation: 1,024 independent cycles. */
    for(i=0;i<LINUX_MAX_PAGES;i++) physical[i]=MK500_ZIMAGE_PA+(LINUX_MAX_PAGES-1-i)*4096;
    REQUIRE(run(flat,LINUX_MAX_BYTES,LINUX_MAX_PAGES)==LINUX_MAX_MOVES);
    physical[0]=physical[1]=0xA1000000;
    REQUIRE(LinuxPagePlan(physical,2,8192,CONTROL,CONTROL_BYTES,SCRATCH,moves,LINUX_MAX_MOVES,&count));
    physical[0]=0xA4000000;
    REQUIRE(LinuxPagePlan(physical,1,4096,CONTROL,CONTROL_BYTES,SCRATCH,moves,LINUX_MAX_MOVES,&count));
    physical[0]=0xA1000001;
    REQUIRE(LinuxPagePlan(physical,1,4096,CONTROL,CONTROL_BYTES,SCRATCH,moves,LINUX_MAX_MOVES,&count));
    physical[0]=CONTROL;
    REQUIRE(LinuxPagePlan(physical,1,4096,CONTROL,CONTROL_BYTES,SCRATCH,moves,LINUX_MAX_MOVES,&count));
    physical[0]=0xA1000000;
    REQUIRE(LinuxPagePlan(physical,1,4096,CONTROL,CONTROL_BYTES,CONTROL-4096,moves,LINUX_MAX_MOVES,&count));
    REQUIRE(LinuxPagePlan(physical,1,4096,CONTROL,CONTROL_BYTES,SCRATCH,moves,0,&count));
    for(n=0;n<3;n++) {
        U32 expected=n==0?0:n==1?8:12;
        for(i=0;i<4;i++) pfns[i]=(0xA3050000u+i*4096)>>expected;
        REQUIRE(!NormalizePinnedPages(pfns,4,normalized,&shift) && shift==expected);
        for(i=0;i<4;i++) REQUIRE(normalized[i]==0xA3050000u+i*4096);
    }
    pfns[0]=0xA3050001; REQUIRE(NormalizePinnedPages(pfns,1,normalized,&shift));
    /* The real kernel fixture is consumed by the compiled ARM mover test. */
    for(i=0;i<pages;i++) {
        physical[i]=MK500_ZIMAGE_PA+((i+29)%pages)*4096;
        if(i%5==0) physical[i]=0xA1000000+i*4096;
    }
    REQUIRE(!LinuxPagePlan(physical,pages,bytes,CONTROL,CONTROL_BYTES,SCRATCH,moves,LINUX_MAX_MOVES,&count));
    header[0]=0x504c4b4d; header[1]=bytes; header[2]=pages; header[3]=count;
    header[4]=CONTROL; header[5]=CONTROL_BYTES; header[6]=SCRATCH;
    file=fopen(argv[2],"wb"); REQUIRE(file);
    REQUIRE(fwrite(header,1,sizeof(header),file)==sizeof(header));
    REQUIRE(fwrite(physical,4,pages,file)==pages);
    REQUIRE(fwrite(moves,sizeof(moves[0]),count,file)==count);
    REQUIRE(fwrite(flat,1,rounded,file)==rounded); fclose(file);
    printf("PASS: %u relocation simulations; capacity, PFN formats, aliases, RAM bounds and kernel SHA256\n",cases);
    free(memory); free(flat); return 0;
}
