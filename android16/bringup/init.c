/* Keyboard-free Linux hardware test. SPDX-License-Identifier: GPL-2.0 */
#include <asm/unistd.h>
#include <asm/fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/poll.h>
#include <linux/reboot.h>
#include <linux/kernel.h>
#include "font8x8.h"
#include "calibration.h"

typedef unsigned short u16;
typedef unsigned int u32;
static volatile u16 *pixels;
static int fbfd = -1, touchfd = -1, sd_ok, sd_partition;
static int raw_x=-1, raw_y=-1, pending_x=-1, pending_y=-1;
static int pen, last_pen, state, pending_pen, input_ok=-1, x_events, y_events;
static struct touch_calibration calibration;
static char message[80] = "Hold cross. Lift when it turns green.";
static char logbuf[32768];
static char calibration_log[8192];
static int calibration_log_bytes, attempt=1;
extern int calibration_selftest(void);

void *memcpy(void *dst, const void *src, unsigned int bytes)
{
    unsigned char *d = dst; const unsigned char *s = src;
    while (bytes--) *d++ = *s++;
    return dst;
}
void *memset(void *dst, int v, unsigned int bytes)
{
    unsigned char *d = dst; while (bytes--) *d++ = v; return dst;
}
static int length(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int equal(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static void copy(char *dst, const char *s) { while ((*dst++ = *s++)) {} }

static long sc(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r0 asm("r0") = a, r1 asm("r1") = b, r2 asm("r2") = c;
    register long r3 asm("r3") = d, r4 asm("r4") = e, r5 asm("r5") = f;
    register long r7 asm("r7") = nr;
    asm volatile ("swi 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory", "cc");
    return r0;
}
static int open_file(const char *s, int flags) { return sc(__NR_open, (long)s, flags, 0644, 0, 0, 0); }
static void close_file(int fd) { if (fd >= 0) sc(__NR_close, fd, 0, 0, 0, 0, 0); }
static int read_file(int fd, void *buf, unsigned int n) { return sc(__NR_read, fd, (long)buf, n, 0, 0, 0); }
static int write_all(int fd, const void *buf, int n)
{
    const char *s = buf; int sent;
    while (n > 0) { sent = sc(__NR_write, fd, (long)s, n, 0, 0, 0); if (sent <= 0) return -1; s += sent; n -= sent; }
    return 0;
}
static int ioctl_file(int fd, u32 request, long value) { return sc(__NR_ioctl, fd, request, value, 0, 0, 0); }
static void wait_ms(int ms) { struct {long sec, nsec;} t = {ms/1000, (ms%1000)*1000000}; sc(__NR_nanosleep, (long)&t, 0, 0, 0, 0, 0); }
static int mount_fs(const char *src, const char *where, const char *fs, unsigned long flags, const char *options)
{ return sc(__NR_mount, (long)src, (long)where, (long)fs, flags, (long)options, 0); }
static char *number(char *out, int value)
{
    char tmp[16]; unsigned int v; int n = 0;
    if (value < 0) { *out++ = '-'; v = 0u - (unsigned int)value; } else v = value;
    do { tmp[n++] = '0' + v % 10; v /= 10; } while (v);
    while (n) *out++ = tmp[--n]; *out = 0; return out;
}
static unsigned int clock_ms(void)
{
    struct {long sec,nsec;} t;
    if(sc(__NR_clock_gettime,1,(long)&t,0,0,0,0)) return 0;
    return (unsigned int)t.sec*1000u+(unsigned int)t.nsec/1000000u;
}

static void trace(const char *s)
{
    int n=length(s);
    if(calibration_log_bytes+n+1>=(int)sizeof(calibration_log)) return;
    copy(calibration_log+calibration_log_bytes,s); calibration_log_bytes+=n;
}
static void trace_value(const char *label,int value)
{
    char digits[16]; number(digits,value); trace(label); trace(digits);
}
static void trace_point(enum cal_event event)
{
    int i=event==CAL_RETRY_POINT?calibration.point:calibration.point-1;
    trace_value("attempt=",attempt); trace_value(" point=",i+1);
    trace(event==CAL_RETRY_POINT?" retry":" saved");
    trace_value(" target_x=",cal_target_x[i]); trace_value(" target_y=",cal_target_y[i]);
    trace_value(" raw_x=",event==CAL_RETRY_POINT?calibration.last_x:calibration.raw_x[i]);
    trace_value(" raw_y=",event==CAL_RETRY_POINT?calibration.last_y:calibration.raw_y[i]);
    trace_value(" hold_ms=",calibration.held_ms); trace_value(" samples=",calibration.last_sample_count);
    trace_value(" jitter_x=",calibration.range_x); trace_value(" jitter_y=",calibration.range_y);
    trace_value(" x_events=",x_events); trace_value(" y_events=",y_events); trace("\n");
}
static void trace_fit(void)
{
    int i;
    trace_value("attempt=",attempt); trace(" fit="); trace(cal_error_name(calibration.error));
    trace_value(" max_error_px=",calibration.max_error); trace("\n");
    for(i=0;i<CAL_POINTS;i++) {
        trace_value("point=",i+1); trace_value(" raw_x=",calibration.raw_x[i]); trace_value(" raw_y=",calibration.raw_y[i]);
        trace_value(" target_x=",cal_target_x[i]); trace_value(" target_y=",cal_target_y[i]);
        trace_value(" error_x=",calibration.residual_x[i]); trace_value(" error_y=",calibration.residual_y[i]); trace("\n");
    }
    trace("coefficients:"); for(i=0;i<6;i++) trace_value(" ",calibration.coefficients[i]); trace(" / 65536\n");
}

static void rect(int x, int y, int w, int h, u16 color)
{
    int row, col;
    if (!pixels) return;
    for (row = y; row < y+h && row < 240; row++)
        for (col = x; col < x+w && col < 320; col++)
            if (row >= 0 && col >= 0) pixels[row*320+col] = color;
}
static void text(int x, int y, const char *s, u16 color)
{
    int row, col; unsigned char bits;
    while (*s && x <= 312) {
        for (row = 0; row < 8; row++) {
            bits = font8x8[(unsigned char)*s*8+row];
            for (col = 0; col < 8; col++) if (bits & (0x80 >> col)) rect(x+col,y+row,1,1,color);
        }
        x += 8; s++;
    }
}
static int free_kib(void)
{
    struct sysinfo si;
    if (sc(__NR_sysinfo, (long)&si, 0, 0, 0, 0, 0)) return -1;
    return (unsigned long long)si.freeram * si.mem_unit / 1024;
}
static void show_raw_coordinates(void)
{
    char line[80];
    copy(line,"RAW X: "); number(line+length(line),raw_x);
    copy(line+length(line)," Y: "); number(line+length(line),raw_y);
    rect(8,204,304,8,0x1082); text(8,204,line,0xcfff);
}
static void screen(void)
{
    char line[80]; int x, y;
    rect(0,0,320,240,0x1082); rect(0,0,320,31,0x2218);
    text(8,5,"MK500 LINUX / ANDROID PREP A3",0xffff);
    text(8,18,"Factory firmware unchanged",0xcfff);
    if (touchfd < 0) text(8,82,"Touch driver missing; use reset.",0xf800);
    else if (input_ok < 0) text(8,82,"Checking touch input and SD...",0xffff);
    else if (!input_ok) {
        text(8,82,"Touch X/Y events unavailable.",0xf800);
        text(8,98,"Read touch-calibration.log on SD.",0xffff);
    }
    else if (state == 0) {
        text(8,36,message,calibration.ready?0x07e0:0xffe0);
        copy(line,"Calibration point "); number(line+length(line),calibration.point+1); copy(line+length(line)," / 5");
        text(8,48,line,0xffff);
        x=cal_target_x[calibration.point]; y=cal_target_y[calibration.point];
        rect(x-12,y,25,1,0xffff); rect(x,y-12,1,25,0xffff);
        rect(x-3,y-3,7,7,calibration.ready?0x07e0:0xf800);
        show_raw_coordinates();
        text(8,216,"Hold each cross, then release.",0xcfff);
    } else {
        text(8,36,sd_ok ? (sd_partition ? "SD: FAT partition mounted" : "SD: FAT card mounted") : "SD: not mounted",sd_ok?0x07e0:0xffe0);
        copy(line,"Free RAM (test): "); number(line+length(line),free_kib()); copy(line+length(line)," KiB");
        text(8,48,line,0xffff); text(8,64,message,0xffe0);
        rect(3,91,314,114,0x0000);
        text(12,97,"Draw here to check the sensor.",0xcfff);
        text(8,80,"Linux ready. Android is next.",0x07e0);
        rect(2,215,103,23,0x2218); rect(108,215,103,23,0x2218); rect(214,215,104,23,0x7800);
        text(17,223,"Save logs",0xffff); text(114,223,"Calibrate",0xffff); text(222,223,"CE5 reset",0xffff);
    }
}

static int save_logs(void)
{
    int fd, n, result; char calibration_text[256], *out = calibration_text, line[160];
    if (!sd_ok) return -1;
    sc(__NR_mkdir,(long)"/sd/ANDROID16_RUN",0755,0,0,0,0);
    n = sc(__NR_syslog,3,(long)logbuf,sizeof(logbuf)-1,0,0,0);
    fd = open_file("/sd/ANDROID16_RUN/linux-kernel.log",O_WRONLY|O_CREAT|O_TRUNC);
    if (fd < 0) return fd;
    result = n > 0 ? write_all(fd,logbuf,n) : -1; close_file(fd);
    copy(line,"MK500 Linux bring-up A3\nAndroid desktop: not included\nInternal Flash: no driver\nSD FAT mounted: yes\nTouch event device: ");
    number(line+length(line),touchfd); copy(line+length(line),"\nFree RAM KiB: ");
    number(line+length(line),free_kib()); copy(line+length(line),"\n");
    fd=open_file("/sd/ANDROID16_RUN/linux-test.log",O_WRONLY|O_CREAT|O_TRUNC);
    if (fd >= 0) { if (write_all(fd,line,length(line))) result=-1; close_file(fd); } else result=-1;
    fd=open_file("/sd/ANDROID16_RUN/touch-calibration.log",O_WRONLY|O_CREAT|O_TRUNC);
    if(fd>=0) { if(write_all(fd,calibration_log,calibration_log_bytes)) result=-1; close_file(fd); } else result=-1;
    if (state == 1) {
        for(n=0;n<6;n++) { out=number(out,calibration.coefficients[n]); *out++=' '; }
        copy(out,"65536\n");
        fd=open_file("/sd/ANDROID16_RUN/touch-calibration.txt",O_WRONLY|O_CREAT|O_TRUNC);
        if (fd>=0) { if(write_all(fd,calibration_text,length(calibration_text))) result=-1; close_file(fd); } else result=-1;
    }
    sc(__NR_sync,0,0,0,0,0,0); return result;
}

static void check_touch_input(void)
{
    u32 types=0, axes[2]={0,0};
    int type_result, axis_result;
    type_result=ioctl_file(touchfd,EVIOCGBIT(0,sizeof(types)),(long)&types);
    axis_result=ioctl_file(touchfd,EVIOCGBIT(EV_ABS,sizeof(axes)),(long)axes);
    input_ok=type_result>=0 && axis_result>=0 &&
        (types & (1u<<EV_ABS)) && (types & (1u<<EV_KEY)) &&
        (axes[0] & (1u<<ABS_X)) && (axes[0] & (1u<<ABS_Y));
    trace_value("input_event_types=",types); trace_value(" EV_ABS=",!!(types & (1u<<EV_ABS)));
    trace_value(" EV_KEY=",!!(types & (1u<<EV_KEY))); trace_value(" ABS_X=",!!(axes[0] & (1u<<ABS_X)));
    trace_value(" ABS_Y=",!!(axes[0] & (1u<<ABS_Y))); trace_value(" capabilities_ok=",input_ok); trace("\n");
    if(!input_ok) trace("Coordinate event capability missing; calibration blocked.\n");
}

static void handle_calibration(unsigned int now)
{
    enum cal_event event=cal_step(&calibration,pen,raw_x,raw_y,now);
    if(event==CAL_NONE) return;
    if(event==CAL_READY) copy(message,"Green: lift to save this point.");
    else if(event==CAL_UNSTABLE || event==CAL_RETRY_POINT) copy(message,"Hold this cross until it turns green.");
    else copy(message,"Hold cross. Lift when it turns green.");
    if(event==CAL_POINT_SAVED || event==CAL_SUCCESS || event==CAL_FAILURE || event==CAL_RETRY_POINT) trace_point(event);
    if(event==CAL_SUCCESS || event==CAL_FAILURE) trace_fit();
    if(event==CAL_SUCCESS) { state=1; last_pen=0; copy(message,"Touch test: draw, save, or reset."); }
    if(event==CAL_FAILURE) {
        attempt++; cal_start(&calibration,now);
        copy(message,"Points did not match. See SD log.");
    }
    screen();
    if(event==CAL_POINT_SAVED || event==CAL_SUCCESS || event==CAL_FAILURE || event==CAL_RETRY_POINT) save_logs();
}

static void handle_test_touch(void)
{
    int x=cal_apply_x(&calibration,raw_x,raw_y),y=cal_apply_y(&calibration,raw_x,raw_y);
    if(pen && y>=115 && y<=202) rect(x-2,y-2,5,5,0x07e0);
    if(pen && !last_pen && y>=212 && y<240 && x>=0 && x<320) {
        if(x<106) { copy(message,save_logs()==0?"Logs saved to SD.":"Cannot save logs to SD."); screen(); }
        else if(x<213) {
            state=0; attempt++; cal_start(&calibration,clock_ms());
            copy(message,"Hold cross. Lift when it turns green."); screen();
        }
        else { save_logs(); sc(__NR_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,LINUX_REBOOT_CMD_RESTART,0,0,0); }
    }
    last_pen=pen;
}

void init_main(unsigned long *stack)
{
    int i, fd, n, tries; char path[64], name[80];
    struct fb_var_screeninfo var; struct fb_fix_screeninfo fix;
    struct input_event events[16]; struct pollfd p;
    if(stack[0]>1 && equal((const char *)stack[2],"--selftest")) {
        i=calibration_selftest(); sc(__NR_exit,i,0,0,0,0,0); for(;;) {}
    }
    mount_fs("proc","/proc","proc",0,0); mount_fs("sysfs","/sys","sysfs",0,0);
    fbfd=open_file("/dev/fb0",O_RDWR);
    if(fbfd<0 || ioctl_file(fbfd,FBIOGET_VSCREENINFO,(long)&var) ||
       ioctl_file(fbfd,FBIOGET_FSCREENINFO,(long)&fix) ||
       var.xres!=320 || var.yres!=240 || var.bits_per_pixel!=16 || fix.line_length!=640) {
        write_all(1,"MK500 Linux: framebuffer missing or incompatible\n",48);
        for(;;) wait_ms(1000);
    }
    pixels=(void *)sc(__NR_mmap2,0,155648,3,1,fbfd,0);
    if((unsigned long)pixels >= 0xfffff000u) { pixels=0; for(;;) wait_ms(1000); }
    fd=open_file("/dev/tty0",O_RDWR); if(fd>=0) { ioctl_file(fd,KDSETMODE,KD_GRAPHICS); close_file(fd); }
    for(i=0;i<4;i++) {
        copy(path,"/dev/input/event"); number(path+length(path),i);
        fd=open_file(path,O_RDONLY|O_NONBLOCK);
        if(fd>=0 && ioctl_file(fd,EVIOCGNAME(sizeof(name)),(long)name)>=0 && equal(name,"MK500 WM9713 touchscreen")) { touchfd=fd; break; }
        close_file(fd);
    }
    cal_start(&calibration,clock_ms()); screen();
    for(tries=0;tries<25;tries++) {
        if(!mount_fs("/dev/mmcblk0p1","/sd","vfat",0,"utf8,umask=000")) { sd_ok=sd_partition=1; break; }
        if(!mount_fs("/dev/mmcblk0","/sd","vfat",0,"utf8,umask=000")) { sd_ok=1; break; }
        wait_ms(200);
    }
    trace("MK500 Linux A3 touchscreen calibration\n7 recent stable samples; 60ms settling; 80ms release debounce\n");
    if(touchfd>=0) check_touch_input();
    cal_start(&calibration,clock_ms()); save_logs(); screen();
    for(;;) {
        if(touchfd<0) { wait_ms(1000); continue; }
        p.fd=touchfd; p.events=POLLIN; p.revents=0;
        if(sc(__NR_poll,(long)&p,1,20,0,0,0)>0) do {
            n=read_file(touchfd,events,sizeof(events));
            for(i=0;i<n/(int)sizeof(events[0]);i++) {
                if(events[i].type==EV_ABS && events[i].code==ABS_X) { pending_x=events[i].value; x_events++; }
                if(events[i].type==EV_ABS && events[i].code==ABS_Y) { pending_y=events[i].value; y_events++; }
                if(events[i].type==EV_KEY && events[i].code==BTN_TOUCH) pending_pen=events[i].value;
                if(events[i].type==EV_SYN && events[i].code==SYN_REPORT) {
                    raw_x=pending_x; raw_y=pending_y; pen=pending_pen;
                    if(state==1) handle_test_touch();
                    else if(input_ok) show_raw_coordinates();
                }
#ifdef SYN_DROPPED
                if(events[i].type==EV_SYN && events[i].code==SYN_DROPPED) {
                    pen=pending_pen=0; state=0; attempt++;
                    trace("Input queue overflow; calibration restarted.\n");
                    cal_start(&calibration,clock_ms()); copy(message,"Input reset. Repeat crosses."); screen();
                }
#endif
            }
        } while(n>0);
        /* A stationary pen need not generate new evdev coordinate changes. */
        if(state==0 && input_ok) handle_calibration(clock_ms());
    }
}
