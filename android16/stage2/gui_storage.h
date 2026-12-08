/* Read-only storage measurements and cache advice for the 64 MiB MK500.
 * SPDX-License-Identifier: GPL-2.0
 * No raw-device writes, clock changes, or internal Flash access.
 */
#ifndef O_DIRECT
#define O_DIRECT 040000
#endif

static void gui_storage_benchmark(void)
{
    char *buffer=(char *)(((unsigned long)capture+4095u)&~4095u);
    unsigned int start,elapsed,bytes;int fd,n,i,error=0;
    fd=open_file(KIT"/system.ext2",O_RDONLY|O_DIRECT);
    trace("SD_read_probe=read-only O_DIRECT on system.ext2; no raw-device writes\n");
    if(fd<0) {trace_value("SD_read_probe_open_result=",fd);return;}
    bytes=0;start=clock_ms();
    for(i=0;i<16;i++) {
        n=read_file(fd,buffer,32768);
        if(n!=32768) {error=n<0?n:-5;break;}
        bytes+=n;if(clock_ms()-start>=5000u) break;
    }
    elapsed=clock_ms()-start;
    trace_value("SD_sequential_read_bytes=",bytes);
    trace_value("SD_sequential_read_ms=",elapsed);
    trace_value("SD_sequential_read_result=",error);
    if(!error) {
        bytes=0;start=clock_ms();
        for(i=0;i<16;i++) {
            unsigned int offset=((i*2389u)&4095u)*4096u;
            n=sc(__NR_lseek,fd,offset,0,0,0,0);
            if(n!=(int)offset) {error=n<0?n:-5;break;}
            n=read_file(fd,buffer,4096);
            if(n!=4096) {error=n<0?n:-5;break;}
            bytes+=n;if(clock_ms()-start>=5000u) break;
        }
        elapsed=clock_ms()-start;
        trace_value("SD_random_4KiB_read_bytes=",bytes);
        trace_value("SD_random_4KiB_read_ms=",elapsed);
        trace_value("SD_random_4KiB_read_result=",error);
    }
    close_file(fd);
}

static void gui_storage_drop_readonly_cache(void)
{
    int fd,result,before=free_kib();
    /* loop0 also caches the backing FAT file. Drop only that clean cache once
     * boot has populated the ext2/application cache; never advise /data. */
    fd=open_file(KIT"/system.ext2",O_RDONLY);
    if(fd<0) {trace_value("system_backing_fadvise_result=",fd);return;}
#ifdef __NR_arm_fadvise64_64
    /* ARM EABI puts advice before the aligned 64-bit offset/length pairs. */
    result=sc(__NR_arm_fadvise64_64,fd,4,0,0,MK500_SYSTEM_IMAGE_BYTES,0);
#else
    result=-38;
#endif
    close_file(fd);
    trace_value("system_backing_fadvise_result=",result);
    trace_value("free_RAM_before_backing_cache_advice_KiB=",before);
    trace_value("free_RAM_after_backing_cache_advice_KiB=",free_kib());
}

static void gui_storage_append(char *out,int *used,int capacity,const char *value)
{
    int n=length(value);
    if(n>capacity-1-*used) n=capacity-1-*used;
    if(n>0) {memcpy(out+*used,value,n);*used+=n;}out[*used]=0;
}

static void dump_storage(void)
{
    const char *paths[]={"/sys/block/mmcblk0/stat","/sys/block/loop0/stat","/sys/block/loop1/stat",
        "/sys/block/mmcblk0/queue/read_ahead_kb","/sys/block/loop0/queue/read_ahead_kb",
        "/sys/block/loop1/queue/read_ahead_kb","/sys/module/lowmemorykiller/parameters/minfree"};
    char out[2048],value[512];int used=0,i,n;
    out[0]=0;gui_storage_append(out,&used,sizeof(out),"MK500 A5.3 storage/memory snapshot; reads only\n");
    for(i=0;i<7;i++) {
        n=read_text(paths[i],value,sizeof(value));if(n<0) continue;
        gui_storage_append(out,&used,sizeof(out),paths[i]);
        gui_storage_append(out,&used,sizeof(out),"\n");
        gui_storage_append(out,&used,sizeof(out),value);
        gui_storage_append(out,&used,sizeof(out),"\n");
    }
    save_file(KIT"/android-storage.log",out,used);
}
