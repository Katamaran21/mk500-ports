/* SD-file bootstrap and Android init service probe. SPDX-License-Identifier: GPL-2.0 */
#include <asm/unistd.h>
#include <asm/fcntl.h>
#include <asm/stat.h>
#include <linux/stat.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/poll.h>
#include <linux/reboot.h>
#include <linux/loop.h>
#include <linux/kernel.h>
#include "image.h"
#include "calibration.h"
#include "font8x8.h"
#include "expected_storage.h"

#define KIT "/sd/ANDROID16_INIT_RUN"
typedef unsigned short u16;
static volatile u16 *pixels;
static char tracebuf[12288], capture[65536], properties[8192];
static int trace_bytes, sd_ok, probe_mode, headless_mode, test_ok, touchfd=-1;
static char status_line[80]="Preparing SD files...";
static struct touch_calibration calibration;
static int pending_x=-1,pending_y=-1,pending_pen,raw_x=-1,raw_y=-1,pen,last_pen;
static unsigned int pressed_at;
static char **process_environment;

void *memcpy(void *dst,const void *src,unsigned int n)
{ unsigned char *d=dst; const unsigned char *s=src; while(n--) *d++=*s++; return dst; }
void *memset(void *dst,int v,unsigned int n)
{ unsigned char *d=dst; while(n--) *d++=v; return dst; }
static int length(const char *s) { int n=0; while(s[n]) n++; return n; }
static int equal(const char *a,const char *b) { while(*a && *a==*b) {a++;b++;} return *a==*b; }
static void copy(char *d,const char *s) { while((*d++=*s++)) {} }
static int contains(const char *text,const char *needle)
{ int i,j; for(i=0;text[i];i++) { for(j=0;needle[j] && text[i+j]==needle[j];j++) {} if(!needle[j]) return 1; } return 0; }
static long sc(long nr,long a,long b,long c,long d,long e,long f)
{
    register long r0 asm("r0")=a,r1 asm("r1")=b,r2 asm("r2")=c;
    register long r3 asm("r3")=d,r4 asm("r4")=e,r5 asm("r5")=f,r7 asm("r7")=nr;
    asm volatile("swi 0" : "+r"(r0) : "r"(r1),"r"(r2),"r"(r3),"r"(r4),"r"(r5),"r"(r7) : "memory","cc");
    return r0;
}
static int open_file(const char *s,int flags) { return sc(__NR_open,(long)s,flags,0644,0,0,0); }
static void close_file(int fd) { if(fd>=0) sc(__NR_close,fd,0,0,0,0,0); }
static int read_file(int fd,void *buf,int n) { return sc(__NR_read,fd,(long)buf,n,0,0,0); }
static int ioctl_file(int fd,unsigned int request,long argument) { return sc(__NR_ioctl,fd,request,argument,0,0,0); }
static void wait_ms(int ms) { struct {long sec,nsec;} t={ms/1000,(ms%1000)*1000000}; sc(__NR_nanosleep,(long)&t,0,0,0,0,0); }
static unsigned int clock_ms(void)
{ struct {long sec,nsec;} t; if(sc(__NR_clock_gettime,1,(long)&t,0,0,0,0)) return 0; return (unsigned int)t.sec*1000u+t.nsec/1000000; }
static int write_all(int fd,const void *buffer,int n)
{ const char *s=buffer; int done; while(n>0) { done=sc(__NR_write,fd,(long)s,n,0,0,0); if(done<=0) return -1; n-=done;s+=done; } return 0; }
static int save_file(const char *name,const char *s,int n)
{ int fd=open_file(name,O_WRONLY|O_CREAT|O_TRUNC),r; if(fd<0) return fd; r=write_all(fd,s,n);close_file(fd);return r; }
static int read_text(const char *name,char *buf,int capacity)
{ int fd=open_file(name,O_RDONLY),n; if(fd<0) return fd; n=read_file(fd,buf,capacity-1);close_file(fd);if(n>=0) buf[n]=0;return n; }
static char *number(char *out,int value)
{ char digits[16]; unsigned int v; int n=0; if(value<0) {*out++='-';v=0u-(unsigned int)value;} else v=value;
  do {digits[n++]='0'+v%10;v/=10;} while(v); while(n) *out++=digits[--n];*out=0;return out; }
static void console(const char *s)
{ int fd=open_file("/dev/console",O_WRONLY); if(fd>=0) {write_all(fd,s,length(s));close_file(fd);} }
static void trace(const char *s)
{ int n=length(s);if(trace_bytes+n+1<(int)sizeof(tracebuf)) {copy(tracebuf+trace_bytes,s);trace_bytes+=n;} }
static void trace_value(const char *name,int value)
{ char digits[16];trace(name);number(digits,value);trace(digits);trace("\n"); }
static int mount_fs(const char *source,const char *target,const char *fs,unsigned long flags,const char *options)
{ return sc(__NR_mount,(long)source,(long)target,(long)fs,flags,(long)options,0); }
static int free_kib(void)
{ struct sysinfo info;if(sc(__NR_sysinfo,(long)&info,0,0,0,0,0)) return -1;return (unsigned long long)info.freeram*info.mem_unit/1024; }
static void rect(int x,int y,int w,int h,u16 color)
{ int a,b;if(!pixels) return;for(a=y;a<y+h && a<240;a++) for(b=x;b<x+w && b<320;b++) if(a>=0 && b>=0) pixels[a*320+b]=color; }
static void text(int x,int y,const char *s,u16 color)
{ int row,col;unsigned char bits;while(*s && x<=312) {for(row=0;row<8;row++) {bits=font8x8[(unsigned char)*s*8+row];for(col=0;col<8;col++) if(bits&(0x80>>col)) rect(x+col,y+row,1,1,color);} x+=8;s++;} }
static void framebuffer(void)
{
    int fd,tty; struct fb_var_screeninfo var;struct fb_fix_screeninfo fix;
    if(headless_mode) return;
    fd=open_file("/dev/fb0",O_RDWR);if(fd<0) fd=open_file("/dev/graphics/fb0",O_RDWR);
    if(fd<0) return;
    if(ioctl_file(fd,FBIOGET_VSCREENINFO,(long)&var) || ioctl_file(fd,FBIOGET_FSCREENINFO,(long)&fix) ||
       var.xres!=320 || var.yres!=240 || var.bits_per_pixel!=16 || fix.line_length!=640) {close_file(fd);return;}
    pixels=(void *)sc(__NR_mmap2,0,155648,3,1,fd,0);
    if((unsigned long)pixels>=0xfffff000u) pixels=0;
    close_file(fd);tty=open_file("/dev/tty0",O_RDWR);if(tty>=0) {ioctl_file(tty,KDSETMODE,KD_GRAPHICS);close_file(tty);}
}
static void screen(void)
{
    char line[80];
    rect(0,0,320,240,0x1082);rect(0,0,320,31,0x2218);
    text(8,5,"MK500 ANDROID INIT / A4",0xffff);text(8,18,"Android 1.6 / SD filesystem test",0xcfff);
    text(8,43,status_line,test_ok?0x07e0:0xffe0);
    if(probe_mode && test_ok) {
        text(8,63,"Android init is running as PID 1",0x07e0);
        text(8,79,"/system: SD image, read-only",0xffff);
        text(8,95,"/data: SD image, read-write",0xffff);
        text(8,111,"Android getprop: version 1.6",0xffff);
        copy(line,"Free RAM: ");number(line+length(line),free_kib());copy(line+length(line)," KiB");text(8,127,line,0xcfff);
        text(8,151,"Home screen is the next stage.",0xcfff);
    }
    text(8,184,"Logs: ANDROID16_INIT_RUN on SD",0xcfff);
    text(8,198,"Hold a button, then release.",0xcfff);
    rect(4,215,149,23,0x2218);rect(167,215,149,23,0x7800);
    text(43,223,"Save logs",0xffff);text(207,223,"CE5 reset",0xffff);
}
static int save_logs(void)
{
    int n,result;
    if(!sd_ok) return -1;
    result=save_file(probe_mode?KIT"/android-init.log":KIT"/android-stage0.log",tracebuf,trace_bytes);
    n=sc(__NR_syslog,3,(long)capture,sizeof(capture)-1,0,0,0);
    if(n>0 && save_file(KIT"/android-kernel.log",capture,n)) result=-1;
    n=read_text("/proc/mounts",capture,sizeof(capture));
    if(n>0 && save_file(KIT"/android-mounts.log",capture,n)) result=-1;
    sc(__NR_sync,0,0,0,0,0,0);return result;
}
static void device_node(const char *path,int mode,int major,int minor)
{ sc(__NR_mknod,(long)path,mode,(major<<8)|minor,0,0,0); }
static int loop_fd(int index)
{
    const char *path=index?"/dev/loop1":"/dev/loop0";
    device_node(path,S_IFBLK|0600,7,index);return open_file(path,O_RDWR);
}
static int clean_mounts(void)
{
    int fd,i,result=0,r;
    sc(__NR_sync,0,0,0,0,0,0);
    r=sc(__NR_umount2,(long)"/data",0,0,0,0,0);if(r && r!=-22) result=r;
    r=sc(__NR_umount2,(long)"/system",0,0,0,0,0);if(r && r!=-22) result=r;
    for(i=1;i>=0;i--) {fd=loop_fd(i);if(fd>=0) {r=ioctl_file(fd,LOOP_CLR_FD,0);if(r && r!=-6) result=r;close_file(fd);}}
    r=sc(__NR_umount2,(long)"/sd",0,0,0,0,0);if(r && r!=-22) result=r;
    return result;
}
static void reset(void)
{save_logs();copy(status_line,"Returning to factory CE5...");screen();clean_mounts();sc(__NR_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,LINUX_REBOOT_CMD_RESTART,0,0,0);}
static int integer(const char **cursor,int *value)
{
    const char *s=*cursor;unsigned int v=0;int negative=0,have=0;
    while(*s==' ' || *s=='\n' || *s=='\r' || *s=='\t') s++;
    if(*s=='-') {negative=1;s++;}
    while(*s>='0' && *s<='9') {if(v>214748364u || (v==214748364u && *s>'7')) return 0;v=v*10+*s++-'0';have=1;}
    if(!have) return 0;*value=negative?-(int)v:(int)v;*cursor=s;return 1;
}
static void touch(void)
{
    int i,fd,scale;char path[40],name[80],cal[160];const char *cursor=cal;
    if(headless_mode || read_text(KIT"/touch-calibration.txt",cal,sizeof(cal))<=0) return;
    for(i=0;i<6;i++) if(!integer(&cursor,&calibration.coefficients[i])) return;
    if(!integer(&cursor,&scale) || scale!=65536) return;
    for(i=0;i<8;i++) {
        copy(path,"/dev/input/event");number(path+length(path),i);fd=open_file(path,O_RDONLY|O_NONBLOCK);
        if(fd>=0 && ioctl_file(fd,EVIOCGNAME(sizeof(name)),(long)name)>=0 && equal(name,"MK500 WM9713 touchscreen")) {touchfd=fd;return;}
        close_file(fd);
    }
}
static void buttons(void)
{
    struct input_event events[16];struct pollfd p;int n,i,x,y;
    if(touchfd<0) {wait_ms(200);return;}
    p.fd=touchfd;p.events=POLLIN;p.revents=0;
    if(sc(__NR_poll,(long)&p,1,20,0,0,0)<=0) return;
    n=read_file(touchfd,events,sizeof(events));
    for(i=0;i<n/(int)sizeof(events[0]);i++) {
        if(events[i].type==EV_ABS && events[i].code==ABS_X) pending_x=events[i].value;
        if(events[i].type==EV_ABS && events[i].code==ABS_Y) pending_y=events[i].value;
        if(events[i].type==EV_KEY && events[i].code==BTN_TOUCH) pending_pen=events[i].value;
        if(events[i].type==EV_SYN && events[i].code==SYN_REPORT) {
            raw_x=pending_x;raw_y=pending_y;pen=pending_pen;
            if(pen && !last_pen) pressed_at=clock_ms();
            if(!pen && last_pen && clock_ms()-pressed_at>=120u && raw_x>=0 && raw_y>=0) {
                x=cal_apply_x(&calibration,raw_x,raw_y);y=cal_apply_y(&calibration,raw_x,raw_y);
                if(y>=212 && y<240 && x>=0 && x<320) {
                    if(x<160) {copy(status_line,save_logs()==0?"Logs saved to SD.":"SD log write failed.");screen();}
                    else reset();
                }
            }
            last_pen=pen;
        }
    }
}
static void fail(const char *reason,int code)
{
    trace("FAILED: ");trace(reason);trace("\n");trace_value("errno_or_result=",code);save_logs();
    console("MK500_ANDROID_INIT_TEST_FAIL: ");console(reason);console("\n");
    copy(status_line,reason);screen();touch();for(;;) buttons();
}
static unsigned int word(const unsigned char *s)
{return s[0]|((unsigned int)s[1]<<8)|((unsigned int)s[2]<<16)|((unsigned int)s[3]<<24);}
static int attach_image(const char *path,int index,unsigned int bytes,int readonly)
{
    int source,loop,result;struct stat64 st;struct loop_info64 info;unsigned char header[2048];
    source=open_file(path,readonly?O_RDONLY:O_RDWR);if(source<0) return source;
    result=sc(__NR_fstat64,source,(long)&st,0,0,0,0);
    if(result || (st.st_mode&S_IFMT)!=S_IFREG || st.st_size!=bytes) {close_file(source);return result?result:-22;}
    result=read_file(source,header,sizeof(header));
    if(result!=(int)sizeof(header) || header[1080]!=0x53 || header[1081]!=0xef ||
       word(header+1120)&~2u || word(header+1124)&~3u) {close_file(source);return -22;}
    loop=loop_fd(index);if(loop<0) {close_file(source);return loop;}
    result=ioctl_file(loop,LOOP_SET_FD,source);
    if(!result) {
        memset(&info,0,sizeof(info));info.lo_flags=readonly?LO_FLAGS_READ_ONLY:0;copy((char *)info.lo_file_name,path);
        result=ioctl_file(loop,LOOP_SET_STATUS64,(long)&info);
        if(result) ioctl_file(loop,LOOP_CLR_FD,0);
    }
    close_file(loop);close_file(source);return result;
}
static int sha_file(const char *path,unsigned char digest[32])
{
    int fd=open_file(path,O_RDONLY),n;unsigned char buffer[2048];SHA256_CONTEXT hash;
    if(fd<0) return fd;Sha256Init(&hash);
    while((n=read_file(fd,buffer,sizeof(buffer)))>0) Sha256Update(&hash,buffer,n);
    close_file(fd);if(n<0) return n;Sha256Final(&hash,digest);return 0;
}
static void digest_text(const unsigned char *digest,char text[65])
{const char *hex="0123456789abcdef";int i;for(i=0;i<32;i++) {text[i*2]=hex[digest[i]>>4];text[i*2+1]=hex[digest[i]&15];} text[64]=0;}
static int get_properties(void)
{
    long pid;int fd,status,result;unsigned int start;char *argv[]={"/system/bin/getprop",0};
    fd=open_file(KIT"/android-properties.log",O_WRONLY|O_CREAT|O_TRUNC);if(fd<0) return fd;
    pid=sc(__NR_fork,0,0,0,0,0,0);if(pid<0) {close_file(fd);return pid;}
    if(pid==0) {
        sc(__NR_dup2,fd,1,0,0,0,0);sc(__NR_dup2,fd,2,0,0,0,0);close_file(fd);
        result=sc(__NR_execve,(long)"/system/bin/toolbox",(long)argv,(long)process_environment,0,0,0);
        sc(__NR_exit,127,0,0,0,0,0);for(;;) {}
    }
    close_file(fd);start=clock_ms();
    for(;;) {
        result=sc(__NR_wait4,pid,(long)&status,1,0,0,0);
        if(result==pid) return status;
        if(result<0 && result!=-4) return result;
        if(clock_ms()-start>10000u) {sc(__NR_kill,pid,9,0,0,0,0);sc(__NR_wait4,pid,(long)&status,0,0,0,0);return -110;}
        wait_ms(20);
    }
}
static void probe(void)
{
    int parent,pid,n,result,fd,before=0,after;char executable[160],hash_text[65],counter[40];
    const char *cursor;unsigned char hash[32];
    probe_mode=1;sd_ok=read_text("/proc/mounts",capture,sizeof(capture))>0 && contains(capture," /sd vfat ");
    trace("MK500 Android init A4 service probe\n");
    pid=sc(__NR_getpid,0,0,0,0,0,0);parent=sc(__NR_getppid,0,0,0,0,0,0);
    trace_value("probe_PID=",pid);trace_value("probe_PPID=",parent);
    n=sc(__NR_readlink,(long)"/proc/1/exe",(long)executable,sizeof(executable)-1,0,0,0);
    if(n<0) fail("Cannot read Android init process",n);executable[n]=0;
    trace("PID1_executable=");trace(executable);trace("\n");
    result=sha_file("/proc/1/exe",hash);if(result) fail("Cannot verify Android init",result);
    digest_text(hash,hash_text);trace("PID1_SHA256=");trace(hash_text);trace("\n");
    if(parent!=1 || !equal(executable,"/sbin/android-init") || !BytesEqual(hash,mk500AndroidInitSha256,32)) fail("Android init PID1 check failed",-22);
    if(!sd_ok || !contains(capture," /system ext2 ro,") || !contains(capture," /data ext2 rw,")) fail("SD loop mounts not ready",-22);
    trace("system_mount=ext2 read-only\ndata_mount=ext2 read-write\n");
    fd=open_file("/system/build.prop",O_WRONLY);
    if(fd>=0) close_file(fd);
    trace_value("system_write_open_result=",fd);
    if(fd!=-30) fail("System image is not read-only",fd);
    result=get_properties();trace_value("Android_getprop_wait_status=",result);
    if(result) fail("Android getprop execution failed",result);
    n=read_text(KIT"/android-properties.log",properties,sizeof(properties));if(n<0) fail("Cannot read Android properties",n);
    if(!contains(properties,"[ro.build.version.release]: [1.6]") || !contains(properties,"[ro.mk500.stage]: [init-a4]") ||
       !contains(properties,"[ro.mk500.storage]: [sd-loop-ext2]") || !contains(properties,"[init.svc.mk500_probe]: [running]")) fail("Android properties not ready",-22);
    trace("Android_version=1.6\nAndroid_property_service=confirmed\ninit.svc.mk500_probe=running\n");
    n=read_text("/data/mk500/boot-counter.txt",counter,sizeof(counter));
    if(n>0) {cursor=counter;if(!integer(&cursor,&before) || before<0 || before>1000000) fail("Data boot counter is invalid",-22);}
    else if(n!=-2) fail("Cannot read data image",n);
    after=before+1;number(counter,after);copy(counter+length(counter),"\n");
    result=save_file("/data/mk500/boot-counter.txt",counter,length(counter));if(result) fail("Data image write failed",result);
    n=read_text("/data/mk500/boot-counter.txt",capture,sizeof(capture));
    if(n<=0 || !equal(counter,capture)) fail("Data image readback failed",-22);
    trace_value("data_boot_counter_before=",before);trace_value("data_boot_counter_after=",after);
    trace_value("free_RAM_KiB=",free_kib());trace("CHECK_OK: Android init PID1, SDK getprop, SD ext2 RO/RW verified\n");
    test_ok=1;copy(status_line,"Android init + SD test passed.");screen();
    if(save_logs()) fail("Cannot save Android logs to SD",-5);
    if(headless_mode) {
        result=clean_mounts();
        if(result) {console("MK500_ANDROID_INIT_TEST_FAIL: clean unmount failed\n");for(;;) wait_ms(200);}
        console("MK500_ANDROID_INIT_TEST_PASS\n");for(;;) wait_ms(200);
    }
    touch();for(;;) buttons();
}
void init_main(unsigned long *stack)
{
    int i,result;char commandline[2048];
    char *argv[]={"/init",0};char *env[]={"PATH=/sbin:/system/bin","ANDROID_ROOT=/system","ANDROID_DATA=/data",0};
    process_environment=(char **)(stack+stack[0]+2);
    mount_fs("proc","/proc","proc",0,0);mount_fs("sysfs","/sys","sysfs",0,0);
    headless_mode=read_text("/proc/cmdline",commandline,sizeof(commandline))>0 && contains(commandline,"mk500.test=headless");
    framebuffer();
    if(stack[0]>1 && equal((const char *)stack[2],"--probe")) {probe();return;}
    trace("MK500 Android init A4 stage0\nStorage policy: regular files on removable SD; no internal Flash\n");
    screen();device_node("/dev/mmcblk0",S_IFBLK|0600,179,0);device_node("/dev/mmcblk0p1",S_IFBLK|0600,179,1);
    for(i=0;i<50;i++) {
        if(!mount_fs("/dev/mmcblk0p1","/sd","vfat",6,"utf8,umask=022") ||
           !mount_fs("/dev/mmcblk0","/sd","vfat",6,"utf8,umask=022")) {sd_ok=1;break;}
        wait_ms(200);
    }
    if(!sd_ok) fail("SD FAT mount failed",-19);
    trace("SD FAT mounted\n");save_logs();copy(status_line,"Opening SD filesystem images...");screen();
    result=attach_image(KIT"/system.ext2",0,MK500_SYSTEM_IMAGE_BYTES,1);
    trace_value("system_loop_attach_result=",result);if(result) fail("System image attach failed",result);
    result=mount_fs("/dev/loop0","/system","ext2",1|2|4,0);trace_value("system_mount_result=",result);if(result) fail("System image mount failed",result);
    result=attach_image(KIT"/data.ext2",1,MK500_DATA_IMAGE_BYTES,0);
    trace_value("data_loop_attach_result=",result);if(result) fail("Data image attach failed",result);
    result=mount_fs("/dev/loop1","/data","ext2",2|4,0);trace_value("data_mount_result=",result);if(result) fail("Data image mount failed",result);
    trace("SD ext2 images mounted; no filesystem image copied into RAM\n");save_logs();
    copy(status_line,"Starting Android 1.6 init...");screen();trace("EXEC_ANDROID_INIT: /sbin/android-init becomes PID1\n");save_logs();
    result=sc(__NR_execve,(long)"/sbin/android-init",(long)argv,(long)env,0,0,0);
    fail("Android init exec failed",result);
}
