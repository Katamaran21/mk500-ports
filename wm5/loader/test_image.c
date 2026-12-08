#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "image.h"
#include "expected_image.h"

static int failed;
static void CheckTest(int okay,const char *label) { if (!okay) { fprintf(stderr,"FAIL: %s\n",label); ++failed; } }
#define CHECK(condition,label) CheckTest(condition,label)
static void Write32(U8 *p, U32 value) { p[0]=(U8)value; p[1]=(U8)(value>>8); p[2]=(U8)(value>>16); p[3]=(U8)(value>>24); }
static U32 Read32(const U8 *p) { return p[0]|((U32)p[1]<<8)|((U32)p[2]<<16)|((U32)p[3]<<24); }
typedef struct MEMORY_READER { const U8 *data; U32 bytes, cursor, largest; } MEMORY_READER;
static int ReadMemory(void *context, U8 *output, U32 bytes)
{
    MEMORY_READER *reader=(MEMORY_READER *)context;
    if (bytes>reader->bytes-reader->cursor) return 0;
    if (bytes>reader->largest) reader->largest=bytes;
    memcpy(output,reader->data+reader->cursor,bytes); reader->cursor+=bytes;
    return 1;
}
static void CheckHash(const char *value, U32 count, const char *wanted)
{
    U8 digest[32], streaming[32]; char actual[65]; U32 i;
    SHA256_CONTEXT context;
    Sha256((const U8 *)value,count,digest);
    for (i=0;i<32;++i) sprintf(actual+i*2,"%02x",digest[i]);
    CHECK(strcmp(actual,wanted)==0,"SHA256 standard vector");
    Sha256Init(&context);
    for (i=0;i<count;++i) Sha256Update(&context,(const U8 *)value+i,1);
    Sha256Final(&context,streaming);
    CHECK(BytesEqual(digest,streaming,32),"incremental SHA256 across byte boundaries");
}

static U32 fixturePhysical[MK500_MAX_IMAGE_PAGES];
static RAM_MOVE fixtureMoves[MK500_MAX_PAGE_MOVES];

static void CheckPageMoves(const U8 *flat, U32 span, const char *fixture)
{
    const U32 control=0xA3E84000u, controlBytes=0x80000u, scratch=0xA3EF4000u;
    U32 pages=(span+4095u)/4096u, count=0, i, test, bytes, shift, pfns[3], actual[3];
    U8 *ram=(U8 *)malloc(0x4000000u);
    FILE *output;
    const char *reason;
    if (!ram) { CHECK(0,"RAM relocation test allocation"); return; }
    pfns[0]=0xA1234000u; pfns[1]=0xA1800000u; pfns[2]=0xA3FFF000u;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)==NULL && shift==0 &&
          actual[0]==pfns[0] && actual[1]==pfns[1] && actual[2]==pfns[2],"ARM byte-address PFNs retain physical addresses");
    CHECK(NormalizePinnedPages(pfns,3,pfns,&shift)==NULL && shift==0 &&
          pfns[0]==0xA1234000u && pfns[1]==0xA1800000u && pfns[2]==0xA3FFF000u,"ARM PFNs normalize in place");
    pfns[0]=0xA0000000u;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)==NULL && actual[0]==0xA0000000u,"first installed RAM page accepts");
    pfns[0]=0xA4000000u;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)!=NULL,"first raw PFN beyond 64 MiB rejects");
    pfns[0]=0xA1234000u; pfns[1]=0xA4000000u;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)!=NULL,"later raw PFN beyond 64 MiB rejects");
    pfns[1]=0x9FFFF000u;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)!=NULL,"raw PFN below installed RAM rejects");
    pfns[1]=0xA1800001u;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)!=NULL,"unaligned raw PFN rejects");
    pfns[1]=0xA1800000u; pfns[2]=0xA3FFF001u;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)!=NULL,"unaligned final raw PFN rejects");
    pfns[0]=0x00A12340u; pfns[1]=0x00A18000u; pfns[2]=0x00A3FFF0u;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)==NULL && shift==8 && actual[0]==0xA1234000u,"8-bit compact PFN normalization");
    pfns[0]=0x000A1234u; pfns[1]=0x000A1800u; pfns[2]=0x000A3FFFu;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)==NULL && shift==12 && actual[2]==0xA3FFF000u,"12-bit PFN normalization");
    pfns[1]=0x000A4000u;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)!=NULL,"PFNs beyond installed RAM reject");
    pfns[1]=0xFFFFFFFFu;
    CHECK(NormalizePinnedPages(pfns,3,actual,&shift)!=NULL,"wrapping compact PFN rejects");
    for (test=0;test<4;++test) {
        for (i=0;i<pages;++i) {
            if (test==0) fixturePhysical[i]=0xA0180000u+i*8192u;
            else if (test==1) fixturePhysical[i]=i+1<pages?MK500_IMAGE_PA+(i+1)*4096u:0xA3000000u;
            else if (test==2) fixturePhysical[i]=MK500_IMAGE_PA+((i^1u)<pages?(i^1u):i)*4096u;
            else fixturePhysical[i]=MK500_IMAGE_PA+((i+17u)%pages)*4096u;
        }
        memset(ram+control-0xA0000000u,0x5A,controlBytes);
        for (i=0;i<pages;++i) {
            U8 *to=ram+fixturePhysical[i]-0xA0000000u;
            bytes=span-i*4096u;
            if (bytes>4096u) bytes=4096u;
            memset(to,0,4096u); memcpy(to,flat+i*4096u,bytes);
        }
        reason=BuildPageMovePlan(fixturePhysical,pages,span,control,controlBytes,scratch,
                                 fixtureMoves,MK500_MAX_PAGE_MOVES,&count);
        CHECK(reason==NULL,"fragmented/cyclic image relocation plan builds");
        if (reason) { fprintf(stderr,"Move plan: %s\n",reason); continue; }
        for (i=0;i<count;++i) {
            RAM_MOVE *move=&fixtureMoves[i];
            CHECK(move->bytes==4096u,"page move size is bounded");
            CHECK(move->destination==scratch || (move->destination>=MK500_IMAGE_PA &&
                  move->destination<MK500_IMAGE_PA+pages*4096u),"page move destination is image or scratch only");
            memcpy(ram+move->destination-0xA0000000u,ram+move->source-0xA0000000u,move->bytes);
        }
        CHECK(!memcmp(ram+MK500_IMAGE_PA-0xA0000000u,flat,span),"page relocation preserves the complete WM5 ROM");
        for (i=0;i<controlBytes;++i)
            if ((i < scratch-control || i >= scratch-control+4096u) && ram[control-0xA0000000u+i]!=0x5A) { CHECK(0,"page moves preserve boot code and metadata"); break; }
        if (test==2 && fixture) {
            U32 header[7]={0x47504B4Du,span,pages,count,control,controlBytes,scratch};
            U8 padding[4096]={0};
            output=fopen(fixture,"wb");
            CHECK(output!=NULL,"ARM trampoline fixture opens");
            if (output) {
                CHECK(fwrite(header,sizeof(header),1,output)==1,"ARM fixture header writes");
                CHECK(fwrite(fixturePhysical,sizeof(U32),pages,output)==pages,"ARM fixture PFNs write");
                CHECK(fwrite(fixtureMoves,sizeof(RAM_MOVE),count,output)==count,"ARM fixture move plan writes");
                CHECK(fwrite(flat,1,span,output)==span,"ARM fixture complete image writes");
                bytes=pages*4096u-span;
                if (bytes) CHECK(fwrite(padding,1,bytes,output)==bytes,"ARM fixture tail padding writes");
                fclose(output);
            }
        }
    }
    fixturePhysical[0]=0x00001000u;
    CHECK(BuildPageMovePlan(fixturePhysical,pages,span,control,controlBytes,scratch,fixtureMoves,MK500_MAX_PAGE_MOVES,&count)!=NULL,"Flash source page rejects");
    fixturePhysical[0]=fixturePhysical[1];
    CHECK(BuildPageMovePlan(fixturePhysical,pages,span,control,controlBytes,scratch,fixtureMoves,MK500_MAX_PAGE_MOVES,&count)!=NULL,"aliased pinned pages reject");
    fixturePhysical[0]=control;
    CHECK(BuildPageMovePlan(fixturePhysical,pages,span,control,controlBytes,scratch,fixtureMoves,MK500_MAX_PAGE_MOVES,&count)!=NULL,"source overlap with trampoline rejects");
    for (i=0;i<pages;++i) fixturePhysical[i]=0xA0180000u+i*8192u;
    CHECK(BuildPageMovePlan(fixturePhysical,pages,span,control,controlBytes,scratch,fixtureMoves,0,&count)!=NULL,"undersized move table rejects");
    CHECK(BuildPageMovePlan(fixturePhysical,pages,span,control,controlBytes,0xA000F000u,fixtureMoves,MK500_MAX_PAGE_MOVES,&count)!=NULL,"scratch outside control allocation rejects");
    CHECK(BuildPageMovePlan(fixturePhysical,pages,span,control,1u,control,fixtureMoves,MK500_MAX_PAGE_MOVES,&count)!=NULL,"control allocation smaller than a scratch page rejects");
    CHECK(BuildPageMovePlan(fixturePhysical,pages,span,control+4096u,controlBytes,scratch,fixtureMoves,MK500_MAX_PAGE_MOVES,&count)!=NULL,"unaligned ARM page directory rejects");
    CHECK(BuildPageMovePlan(fixturePhysical,pages,span,control,controlBytes,control+controlBytes,fixtureMoves,MK500_MAX_PAGE_MOVES,&count)!=NULL,"scratch beyond the control allocation rejects");
    free(ram);
}

int main(int argc,char **argv)
{
    FILE *file; long size; U8 *raw,*changed,*flat,*streamFlat; U32 hdr, offset, i, count; BIN_IMAGE image, streamImage;
    MEMORY_READER reader;
    U8 digest[32], small[41] = {'B','0','0','0','F','F',10};
    if (argc!=2 && argc!=3) return 2;
    CheckHash("",0,"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CheckHash("abc",3,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CheckHash("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",56,
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    file=fopen(argv[1],"rb"); if (!file) return 2;
    fseek(file,0,SEEK_END); size=ftell(file); fseek(file,0,SEEK_SET);
    raw=(U8 *)malloc(size); changed=(U8 *)malloc(size);
    if (!raw||!changed||fread(raw,1,size,file)!=(size_t)size) return 2;
    fclose(file);
    CHECK(ParseBin(raw,(U32)size,&image)==NULL,"built BIN parses");
    if (failed) return 1;
    flat=(U8 *)malloc(image.span); if (!flat) return 2;
    LoadFlat(raw,&image,flat); CHECK(CheckRom(flat,&image)==NULL,"ARMV4I CE5 kernel and WM5 system ROM validates");
    CheckPageMoves(flat,image.span,argc==3?argv[2]:NULL);
    Sha256(raw,(U32)size,digest); CHECK(BytesEqual(digest,mk500ExpectedSha256,32),"built image SHA256 agrees with Python");
    streamFlat=(U8 *)malloc(image.span); if (!streamFlat) return 2;
    reader.data=raw; reader.bytes=(U32)size; reader.cursor=reader.largest=0;
    CHECK(LoadBinStream(ReadMemory,&reader,(U32)size,streamFlat,image.span,&streamImage,digest)==NULL,"streaming desktop BIN loads");
    CHECK(reader.largest<=65536u && reader.cursor==(U32)size,"streaming uses bounded reads and consumes exact file");
    CHECK(BytesEqual(digest,mk500ExpectedSha256,32),"streaming image SHA256 agrees with Python");
    CHECK(!memcmp(flat,streamFlat,image.span),"streaming and existing loaders produce identical ROM bytes");
    CHECK(CheckRom(streamFlat,&streamImage)==NULL,"streamed ARMV4I desktop ROM validates");
    reader.cursor=0;
    CHECK(LoadBinStream(ReadMemory,&reader,(U32)size,streamFlat,image.span-1,&streamImage,digest)!=NULL,"undersized staging buffer rejects");
    reader.cursor=0; reader.bytes=(U32)size-1;
    CHECK(LoadBinStream(ReadMemory,&reader,(U32)size,streamFlat,image.span,&streamImage,digest)!=NULL,"short streaming file rejects");
    reader.data=changed; reader.bytes=(U32)size; reader.cursor=0;
    memcpy(changed,raw,size); Write32(changed+15,0x00010000u);
    CHECK(LoadBinStream(ReadMemory,&reader,(U32)size,streamFlat,image.span,&streamImage,digest)!=NULL,"streaming Flash target rejects before payload write");
    reader.cursor=0; memcpy(changed,raw,size); changed[27]^=1;
    CHECK(LoadBinStream(ReadMemory,&reader,(U32)size,streamFlat,image.span,&streamImage,digest)!=NULL,"streaming checksum mismatch rejects");
    memcpy(changed,raw,size);
    for (i=27;i+1<image.records[0].fileOffset+image.records[0].bytes;++i)
        if (changed[i]<255 && changed[i+1]>0) { ++changed[i]; --changed[i+1]; break; }
    CHECK(i+1<image.records[0].fileOffset+image.records[0].bytes,"checksum-preserving mutation is available");
    reader.cursor=0;
    CHECK(LoadBinStream(ReadMemory,&reader,(U32)size,streamFlat,image.span,&streamImage,digest)==NULL,"checksums alone permit balanced data changes");
    CHECK(!BytesEqual(digest,mk500ExpectedSha256,32),"image binding catches balanced data changes");
    CHECK(ParseBin(raw,0,&image)!=NULL,"empty input rejects");
    CHECK(ParseBin(raw,14,&image)!=NULL,"truncated BIN header rejects");
    CHECK(ParseBin(raw,(U32)size-1,&image)!=NULL,"truncated terminator rejects");
    memcpy(changed,raw,size); changed[0]='X'; CHECK(ParseBin(changed,(U32)size,&image)!=NULL,"wrong signature rejects");
    memcpy(changed,raw,size); Write32(changed+15,0x00010000u);
    CHECK(ParseBin(changed,(U32)size,&image)!=NULL,"Flash target rejects");
    memcpy(changed,raw,size); Write32(changed+15,0xA0000000u);
    CHECK(ParseBin(changed,(U32)size,&image)!=NULL,"physical address in VA record rejects");
    memcpy(changed,raw,size); Write32(changed+11,0xFFFFFFFFu);
    CHECK(ParseBin(changed,(U32)size,&image)!=NULL,"wrapping span rejects");
    memcpy(changed,raw,size); Write32(changed+19,0xFFFFFFFFu);
    CHECK(ParseBin(changed,(U32)size,&image)!=NULL,"wrapping record rejects");
    CHECK(ParseBin(raw,(U32)size,&image)==NULL,"restore valid BIN");
    offset=image.records[1].fileOffset-12;
    memcpy(changed,raw,size); Write32(changed+offset,image.records[0].address);
    CHECK(ParseBin(changed,(U32)size,&image)!=NULL,"overlapping records reject");
    memcpy(changed,raw,size); changed[27]^=1;
    CHECK(ParseBin(changed,(U32)size,&image)!=NULL,"bad checksum rejects");
    memcpy(changed,raw,size); Write32(changed+size-8,MK500_ENTRY_VA+4u);
    CHECK(ParseBin(changed,(U32)size,&image)!=NULL,"wrong entry rejects");
    memcpy(changed,raw,size); Write32(changed+size-8,0x8C101000u);
    CHECK(ParseBin(changed,(U32)size,&image)!=NULL,"obsolete CE6 entry rejects");
    reader.data=changed; reader.bytes=(U32)size; reader.cursor=0;
    CHECK(LoadBinStream(ReadMemory,&reader,(U32)size,streamFlat,image.span,&streamImage,digest)!=NULL,"streaming obsolete CE6 entry rejects");
    Write32(small+7,MK500_IMAGE_VA); Write32(small+11,MK500_ENTRY_VA-MK500_IMAGE_VA+0x2000u);
    Write32(small+15,MK500_ENTRY_VA); Write32(small+19,2); Write32(small+23,0);
    Write32(small+29,0); Write32(small+33,MK500_ENTRY_VA); Write32(small+37,0);
    CHECK(ParseBin(small,sizeof(small),&image)!=NULL,"partial entry instruction rejects");
    CHECK(ParseBin(raw,(U32)size,&image)==NULL,"restore valid image for ROM checks");
    hdr=Read32(flat+0x44)-image.base;
    count=Read32(flat+hdr+16);
    for (i=0;i<count;++i) {
        offset=Read32(flat+hdr+84+i*32+16)-image.base;
        if (offset < image.span-10 && !strcmp((const char *)flat+offset,"gwes.exe")) {
            flat[offset]='z';
            CHECK(CheckRom(flat,&image)!=NULL,"missing WM5 GWES rejects");
            LoadFlat(raw,&image,flat);
            break;
        }
    }
    CHECK(i<count,"WM5 GWES is present in the tested image");
    for (i=0;i<count;++i) {
        offset=Read32(flat+hdr+84+i*32+16)-image.base;
        if (offset<image.span-13 && !strcmp((const char *)flat+offset,"shell32.exe")) {
            flat[offset]='z';
            CHECK(CheckRom(flat,&image)!=NULL,"missing WM5 shell module rejects");
            LoadFlat(raw,&image,flat); break;
        }
    }
    CHECK(i<count,"WM5 shell module is present in the tested image");
    Write32(flat+hdr+28,0x94000000u);
    CHECK(CheckRom(flat,&image)!=NULL,"128 MiB ROM rejects on 64 MiB hardware");
    LoadFlat(raw,&image,flat); flat[0x40]='X'; CHECK(CheckRom(flat,&image)!=NULL,"invalid ROM signature rejects");
    LoadFlat(raw,&image,flat); Write32(flat+0x44,0x8FFFFFF0u);
    CHECK(CheckRom(flat,&image)!=NULL,"out of range ROMHDR rejects");
    CHECK(!RamAllocationSafe(0x00010000u,0x8000u,image.span),"Flash allocation rejects");
    CHECK(!RamAllocationSafe(0xA000F000u,0x8000u,image.span),"boot reservation allocation rejects");
    CHECK(!RamAllocationSafe(0xA0100000u,0x8000u,image.span),"kernel destination allocation rejects");
    CHECK(!RamAllocationSafe(0xA3FFC000u,0x8000u,image.span),"allocation crossing installed RAM rejects");
    CHECK(!RamAllocationSafe(0xA4000000u,0x8000u,image.span),"128 MiB emulator-only RAM allocation rejects");
    CHECK(!RamAllocationSafe(0xA2000000u,0x400000u,0xFFFFFFFFu),"wrapping image span rejects before RAM allocation");
    CHECK(RamAllocationSafe(0xA2000000u,0x400000u,image.span),"safe staging RAM accepts");
    free(raw);free(changed);free(flat);free(streamFlat);
    if (failed) return 1;
    puts("PASS: pinned-page relocation, streaming SHA256, matched ROM and adversarial BIN/RAM checks"); return 0;
}
