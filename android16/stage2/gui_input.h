/* Calibrated single-touch and navigation bridge for Android 1.6.
 * SPDX-License-Identifier: GPL-2.0
 * WM9713 access stays in the hardware-tested A3 driver.
 */
#include <linux/uinput.h>
#include "mk500-enter.h"

#define MK500_VIRTUAL_INPUT_NAME "MK500 calibrated touch and navigation"
#define MK500_NAV_FIFO "/data/mk500/nav-command"

static int input_output=-1;
static int validation_enter_output=-1;

static int input_event_send(unsigned short type,unsigned short code,int value)
{
    struct input_event event;
    memset(&event,0,sizeof(event));event.type=type;event.code=code;event.value=value;
    return write_all(input_output,&event,sizeof(event));
}

static int input_report(int x,int y,int down)
{
    if(x<0) x=0;if(x>319) x=319;if(y<0) y=0;if(y>239) y=239;
    if(input_event_send(EV_ABS,ABS_X,x) || input_event_send(EV_ABS,ABS_Y,y) ||
       input_event_send(EV_KEY,BTN_TOUCH,down) || input_event_send(EV_SYN,SYN_REPORT,0)) return -5;
    return 0;
}

static int input_key_edge(int code,int down)
{
    if(input_event_send(EV_KEY,code,down) || input_event_send(EV_SYN,SYN_REPORT,0)) return -5;
    return 0;
}

static int input_key(int code)
{
    if(input_key_edge(code,1)) return -5;
    wait_ms(30);
    return input_key_edge(code,0);
}

static int input_calibration(void)
{
    char line[160];const char *cursor=line;int i,scale;
    if(read_text(KIT"/touch-calibration.txt",line,sizeof(line))<=0) return -2;
    for(i=0;i<6;i++) if(!integer(&cursor,&calibration.coefficients[i])) return -22;
    if(!integer(&cursor,&scale) || scale!=65536) return -22;
    trace("Calibration=hardware-confirmed A3 affine coefficients\n");return 0;
}

static int input_device(const char *wanted,int flags,char *matched)
{
    int i,fd;char path[64],name[128];
    for(i=0;i<16;i++) {
        copy(path,"/dev/input/event");number(path+length(path),i);
        fd=open_file(path,flags);
        if(fd>=0 && ioctl_file(fd,EVIOCGNAME(sizeof(name)),(long)name)>=0 && equal(name,wanted)) {
            if(matched) copy(matched,path);return fd;
        }
        close_file(fd);
    }
    return -19;
}

static int input_create(void)
{
    struct uinput_user_dev description;int i,fd,result;
    const int keys[]={BTN_TOUCH,KEY_HOME,KEY_BACK,KEY_MENU,KEY_ENTER};
    device_node("/dev/uinput",S_IFCHR|0600,10,223);
    input_output=open_file("/dev/uinput",O_WRONLY|O_NONBLOCK);
    if(input_output<0) return input_output;
    if(ioctl_file(input_output,UI_SET_EVBIT,EV_KEY) || ioctl_file(input_output,UI_SET_EVBIT,EV_ABS)) return -5;
    for(i=0;i<5;i++) if(ioctl_file(input_output,UI_SET_KEYBIT,keys[i])) return -5;
    if(ioctl_file(input_output,UI_SET_ABSBIT,ABS_X) || ioctl_file(input_output,UI_SET_ABSBIT,ABS_Y)) return -5;
    memset(&description,0,sizeof(description));copy(description.name,MK500_VIRTUAL_INPUT_NAME);
    description.id.bustype=BUS_VIRTUAL;description.id.vendor=0x4d4b;
    description.id.product=500;description.id.version=6;
    description.absmax[ABS_X]=319;description.absmax[ABS_Y]=239;
    if(write_all(input_output,&description,sizeof(description)) || ioctl_file(input_output,UI_DEV_CREATE,0)) return -5;
    for(i=0;i<100;i++) {
        fd=input_device(MK500_VIRTUAL_INPUT_NAME,O_RDONLY|O_NONBLOCK,0);
        if(fd>=0) {
            result=sc(__NR_fchown,fd,1000,1004,0,0,0);
            if(!result) result=sc(__NR_fchmod,fd,0660,0,0,0,0);
            close_file(fd);if(result) return result;
            trace("Virtual_input=ABS_X 0..319, ABS_Y 0..239, BTN_TOUCH, HOME/BACK/MENU/ENTER\n");
            trace("Alphabetic_hardware_keyboard=absent; Android LatinIME remains available\n");return 0;
        }
        wait_ms(20);
    }
    return -110;
}

/* The ARMv5 GUI test supplies a raw evdev key, not simulated PXA registers.
 * Keep its uinput fd alive in the monitor until the normal clean shutdown. */
static int input_validation_enter_create(void)
{
    struct uinput_user_dev description;int i,fd;
    device_node("/dev/uinput",S_IFCHR|0600,10,223);
    validation_enter_output=open_file("/dev/uinput",O_WRONLY|O_NONBLOCK);
    if(validation_enter_output<0) return validation_enter_output;
    if(ioctl_file(validation_enter_output,UI_SET_EVBIT,EV_KEY) ||
       ioctl_file(validation_enter_output,UI_SET_KEYBIT,KEY_ENTER)) return -5;
    memset(&description,0,sizeof(description));copy(description.name,MK500_ENTER_INPUT_NAME);
    description.id.bustype=BUS_VIRTUAL;
    if(write_all(validation_enter_output,&description,sizeof(description)) ||
       ioctl_file(validation_enter_output,UI_DEV_CREATE,0)) return -5;
    for(i=0;i<100;i++) {
        fd=input_device(MK500_ENTER_INPUT_NAME,O_RDONLY|O_NONBLOCK,0);
        if(fd>=0) {close_file(fd);trace("ARMv5 Enter fixture=raw evdev; GPIO and keypad MMIO are not emulated\n");return 0;}
        wait_ms(20);
    }
    return -110;
}

static int input_save_trace(void)
{
    /* Test and hardware input use the same RAM trace; only an explicit log
     * request or the shutdown collector copies it to SD. */
    return save_file("/tmp/mk500-input.log",tracebuf,trace_bytes);
}

static void gui_input(void)
{
    struct pollfd descriptors[3];struct input_event events[32];struct stat64 fifo_stat;
    int raw=-1,enter,fifo,result,n,i,have_x=0,have_y=0,down=0,virtual_down=0,enter_down=0,x=0,y=0,frames=0;
    char raw_path[64],enter_path[64],commands[64];unsigned int saved,enter_pressed=0;long log_child=-1;
    probe_mode=3;sd_ok=1;trace("MK500 Android A5.3 calibrated touchscreen and physical Enter bridge\n");
    result=input_calibration();if(result) fail("Android touch calibration missing",result);
    if(!headless_mode) {
        raw=input_device("MK500 WM9713 touchscreen",O_RDONLY|O_NONBLOCK,raw_path);
        if(raw<0) fail("WM9713 input device not found",raw);
        /* Android consumes only the calibrated device, avoiding duplicate raw events. */
        if(sc(__NR_fchown,raw,0,0,0,0,0) || sc(__NR_fchmod,raw,0600,0,0,0,0))
            fail("Cannot select calibrated Android input",-5);
        trace("Raw_device=");trace(raw_path);trace("\n");
    } else trace("ARMv5 validation: virtual input present; physical WM9713 is not emulated\n");
    enter=input_device(MK500_ENTER_INPUT_NAME,O_RDONLY|O_NONBLOCK,enter_path);
    if(enter<0) fail("Physical Enter input device not found",enter);
    /* Expose Enter through the same Android input/keymap as calibrated touch.
     * Root consumes the raw device, so Android never gets duplicate edges. */
    if(sc(__NR_fchown,enter,0,0,0,0,0) || sc(__NR_fchmod,enter,0600,0,0,0,0))
        fail("Cannot select physical Android Enter",-5);
    trace("Enter_device=");trace(enter_path);trace("; Linux KEY_ENTER=28 -> Android ENTER\n");
    result=input_create();if(result) fail("Cannot register Android touch input",result);
    sc(__NR_mknod,(long)MK500_NAV_FIFO,S_IFIFO|0666,0,0,0,0);
    fifo=open_file(MK500_NAV_FIFO,O_RDWR|O_NONBLOCK|O_NOFOLLOW);
    if(fifo<0 || sc(__NR_fstat64,fifo,(long)&fifo_stat,0,0,0,0) ||
       (fifo_stat.st_mode&S_IFMT)!=S_IFIFO || sc(__NR_fchmod,fifo,0666,0,0,0,0))
        fail("Navigation command channel not ready",-5);
    descriptors[0].fd=raw;descriptors[0].events=POLLIN;
    descriptors[1].fd=fifo;descriptors[1].events=POLLIN;
    descriptors[2].fd=enter;descriptors[2].events=POLLIN;
    trace("CHECK_OK: Android touchscreen, navigation and Enter input ready\n");save_logs();
    input_save_trace();
    if(set_property("sys.mk500.input_ready","1")) fail("Cannot publish Android input",-5);
    saved=clock_ms();
    for(;;) {
        descriptors[0].revents=descriptors[1].revents=descriptors[2].revents=0;
        result=sc(__NR_poll,(long)descriptors,3,100,0,0,0);
        if(result<0 && result!=-4) fail("Android input polling failed",result);
        if(raw>=0 && descriptors[0].revents&POLLIN) {
            n=read_file(raw,events,sizeof(events));
            if(n<0 && n!=-11 && n!=-4) fail("WM9713 event read failed",n);
            for(i=0;i<n/(int)sizeof(events[0]);i++) {
                if(events[i].type==EV_ABS && events[i].code==ABS_X) {x=events[i].value;have_x=1;}
                if(events[i].type==EV_ABS && events[i].code==ABS_Y) {y=events[i].value;have_y=1;}
                if(events[i].type==EV_KEY && events[i].code==BTN_TOUCH) down=events[i].value!=0;
                if(events[i].type==EV_SYN && events[i].code==SYN_REPORT && have_x && have_y && (down || virtual_down)) {
                    int px=cal_apply_x(&calibration,x,y),py=cal_apply_y(&calibration,x,y);
                    if(input_report(px,py,down)) fail("Calibrated input write failed",-5);
                    virtual_down=down;frames++;
                    if(frames<=8) {trace_value("raw_x=",x);trace_value("raw_y=",y);trace_value("screen_x=",px);trace_value("screen_y=",py);}
                }
            }
        }
        if(descriptors[2].revents&POLLIN) {
            n=read_file(enter,events,sizeof(events));
            if(n<0 && n!=-11 && n!=-4) fail("Physical Enter event read failed",n);
            for(i=0;i<n/(int)sizeof(events[0]);i++) {
                if(events[i].type==EV_KEY && events[i].code==KEY_ENTER &&
                   (events[i].value==0 || events[i].value==1) && events[i].value!=enter_down) {
                    enter_down=events[i].value;
                    if(input_key_edge(KEY_ENTER,enter_down)) fail("Android Enter write failed",-5);
                    enter_pressed=enter_down?clock_ms():0;
                    trace(enter_down?"Physical_Enter=DOWN\n":"Physical_Enter=UP\n");input_save_trace();
                }
            }
        }
        if(descriptors[1].revents&POLLIN) {
            n=read_file(fifo,commands,sizeof(commands));
            for(i=0;i<n;i++) {
                if(commands[i]=='H') {trace("Navigation=HOME\n");result=input_key(KEY_HOME);}
                else if(commands[i]=='B') {trace("Navigation=BACK\n");result=input_key(KEY_BACK);}
                else if(commands[i]=='M') {trace("Navigation=MENU\n");result=input_key(KEY_MENU);}
                else if(commands[i]=='L') {
                    trace("Navigation=SAVE_LOGS\n");input_save_trace();result=0;
                    if(log_child<0) {
                        log_child=sc(__NR_fork,0,0,0,0,0,0);
                        if(!log_child) {dump_memory();dump_android_logs();sc(__NR_sync,0,0,0,0,0,0);sc(__NR_exit,0,0,0,0,0,0);for(;;) wait_ms(200);}
                        if(log_child<0) result=log_child;
                    }
                }
                else if(commands[i]=='Q') {
                    trace("Navigation=SAFE_CE5_RETURN\n");input_save_trace();
                    result=set_property("sys.mk500.shutdown","1");
                } else continue;
                trace_value("navigation_result=",result);input_save_trace();
            }
        }
        if(enter_down && clock_ms()-enter_pressed>=5000u) {
            trace("Physical_Enter_hold=SAFE_CE5_RETURN after 5000ms\n");input_save_trace();
            /* The raw key is handled outside Android/Launcher, including ANR. */
            input_key_edge(KEY_ENTER,0);
            result=set_property("sys.mk500.shutdown","1");
            trace_value("Enter_hold_shutdown_result=",result);input_save_trace();
            enter_down=0;
        }
        if(log_child>0) {
            int status;long ended=sc(__NR_wait4,log_child,(long)&status,1,0,0,0);
            if(ended==log_child || (ended<0 && ended!=-4)) log_child=-1;
        }
        if(clock_ms()-saved>10000u) {input_save_trace();saved=clock_ms();}
    }
}
