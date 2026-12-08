/* A5.3 userspace monitor and clean return path. SPDX-License-Identifier: GPL-2.0 */
/* Linux ARM EABI sockaddr_un; stage0 is freestanding and has no libc headers. */
struct mk500_unix_address { unsigned short sun_family; char sun_path[108]; };

static long start_command(const char *executable,char **argv,const char *output)
{
    long pid;int fd,result,i;
    char *shell_args[32];char error_text[32];
    fd=open_file(output,O_WRONLY|O_CREAT|O_TRUNC);if(fd<0) return fd;
    pid=sc(__NR_fork,0,0,0,0,0,0);if(pid<0) {close_file(fd);return pid;}
    if(!pid) {
        sc(__NR_dup2,fd,1,0,0,0,0);sc(__NR_dup2,fd,2,0,0,0,0);close_file(fd);
        result=sc(__NR_execve,(long)executable,(long)argv,(long)process_environment,0,0,0);
        /* Donut's am is executable shell text without a #! line. */
        if(result==-8) {
            shell_args[0]="/system/bin/sh";shell_args[1]=(char *)executable;
            for(i=1;argv[i] && i<30;i++) shell_args[i+1]=argv[i];
            shell_args[i+1]=0;
            if(!argv[i]) result=sc(__NR_execve,(long)"/system/bin/sh",(long)shell_args,(long)process_environment,0,0,0);
        }
        number(error_text,result);write_all(2,"execve_failed=",14);write_all(2,error_text,length(error_text));write_all(2,"\n",1);
        sc(__NR_exit,127,0,0,0,0,0);for(;;) {}
    }
    close_file(fd);return pid;
}

static int command(const char *executable,char **argv,const char *output,int timeout)
{
    long pid;int fd,status,result;unsigned int at;char error_text[32];
    pid=start_command(executable,argv,output);if(pid<0) return pid;
    at=clock_ms();
    for(;;) {
        result=sc(__NR_wait4,pid,(long)&status,1,0,0,0);
        if(result==pid) return status;
        if(result<0 && result!=-4) return result;
        if(clock_ms()-at>(unsigned int)timeout) {
            char path[80];int n;
            copy(path,"/proc/");number(path+length(path),pid);copy(path+length(path),"/status");
            n=read_text(path,capture,sizeof(capture));
            if(n>0) save_file(KIT"/android-command-timeout.log",capture,n);
            fd=open_file(output,O_WRONLY|O_APPEND);
            if(fd>=0) {write_all(fd,"command_timeout_ms=",19);number(error_text,timeout);write_all(fd,error_text,length(error_text));write_all(fd,"\n",1);close_file(fd);}
            sc(__NR_kill,pid,9,0,0,0,0);sc(__NR_wait4,pid,(long)&status,0,0,0,0);return -110;
        }
        wait_ms(20);
    }
}

static void stop_command(long pid)
{
    int status;
    if(pid<=1) return;
    sc(__NR_kill,pid,9,0,0,0,0);
    sc(__NR_wait4,pid,(long)&status,0,0,0,0);
}

static void dump_command_wait(long pid)
{
    char path[80],snapshot[2048];const char *parts[]={"/status","/wchan"};
    int i,n,used=0;
    for(i=0;i<2;i++) {
        copy(path,"/proc/");number(path+length(path),pid);copy(path+length(path),parts[i]);
        n=length(path);memcpy(snapshot+used,path,n);used+=n;snapshot[used++]='\n';
        n=read_text(path,snapshot+used,sizeof(snapshot)-used-1);
        if(n>0) used+=n;
        snapshot[used++]='\n';
        if(used>(int)sizeof(snapshot)-100) break;
    }
    save_file(KIT"/android-command-timeout.log",snapshot,used);
}

static int set_property(const char *name,const char *value)
{
    struct mk500_unix_address address;struct {unsigned int command;char name[32],value[92];} message;
    int fd,result;
    if(length(name)>=32 || length(value)>=92) return -22;
    fd=sc(__NR_socket,1,1,0,0,0,0);if(fd<0) return fd;
    memset(&address,0,sizeof(address));address.sun_family=1;copy(address.sun_path,"/dev/socket/property_service");
    result=sc(__NR_connect,fd,(long)&address,sizeof(address),0,0,0);
    if(!result) {memset(&message,0,sizeof(message));message.command=1;copy(message.name,name);copy(message.value,value);result=write_all(fd,&message,sizeof(message));}
    close_file(fd);return result;
}

static void dump_memory(void);

static int dump_android_logs(void)
{
    char *logcat[]={"logcat","-d","-v","time",0};int result,n;
    result=command("/system/bin/logcat",logcat,KIT"/android-logcat.log",10000);
    n=read_text("/tmp/mk500-input.log",capture,sizeof(capture));
    if(n>0) save_file(KIT"/android-input.log",capture,n);
    save_logs();return result;
}

#include "gui_input.h"

static int line_contains(const char *text,const char *prefix,const char *needle)
{
    char line[512];int n;
    while(*text) {
        n=0;while(*text && *text!='\n') {if(n<(int)sizeof(line)-1) line[n++]=*text;text++;}
        line[n]=0;if(*text) text++;
        if(contains(line,prefix) && contains(line,needle)) return 1;
    }
    return 0;
}

static int read_log_tail(const char *path,char *buffer,int capacity)
{
    int fd,n,end;
    fd=open_file(path,O_RDONLY);if(fd<0) return fd;
    end=sc(__NR_lseek,fd,0,2,0,0,0);
    if(end<0) {close_file(fd);return end;}
    sc(__NR_lseek,fd,end>=capacity?end-capacity+1:0,0,0,0,0);
    n=read_file(fd,buffer,capacity-1);close_file(fd);if(n>=0) buffer[n]=0;return n;
}

static void kill_users(int signal)
{
    unsigned char buf[8192];int fd,n,offset,pid,myid,reclen;char path[64],cmd[2];const char *cursor;
    myid=sc(__NR_getpid,0,0,0,0,0,0);fd=open_file("/proc",O_RDONLY);if(fd<0) return;
    while((n=sc(__NR_getdents64,fd,(long)buf,sizeof(buf),0,0,0))>0) {
        for(offset=0;offset+19<n;offset+=reclen) {
            reclen=buf[offset+16]|(buf[offset+17]<<8);if(reclen<20 || offset+reclen>n) break;
            cursor=(const char *)buf+offset+19;
            if(!integer(&cursor,&pid) || *cursor || pid<=1 || pid==myid) continue;
            copy(path,"/proc/");number(path+length(path),pid);copy(path+length(path),"/cmdline");
            if(read_text(path,cmd,sizeof(cmd))>0) sc(__NR_kill,pid,signal,0,0,0,0);
        }
    }
    close_file(fd);
}

static int java_process(const char *name)
{
    unsigned char buf[8192];int fd,n,offset,pid,reclen;char path[64],cmd[128];const char *cursor;
    fd=open_file("/proc",O_RDONLY);if(fd<0) return fd;
    while((n=sc(__NR_getdents64,fd,(long)buf,sizeof(buf),0,0,0))>0) {
        for(offset=0;offset+19<n;offset+=reclen) {
            reclen=buf[offset+16]|(buf[offset+17]<<8);if(reclen<20 || offset+reclen>n) break;
            cursor=(const char *)buf+offset+19;
            if(!integer(&cursor,&pid) || *cursor || pid<=1) continue;
            copy(path,"/proc/");number(path+length(path),pid);copy(path+length(path),"/cmdline");
            if(read_text(path,cmd,sizeof(cmd))>0 && equal(cmd,name)) {close_file(fd);return pid;}
        }
    }
    close_file(fd);return -2;
}

#include "gui_browser.h"

static void dump_java_waits(void)
{
    const char *names[]={"system_server","com.android.browser"};
    const char *logs[]={KIT"/android-java-system.log",KIT"/android-java-browser.log"};
    int i,pid,fd,n;unsigned int started;char end_marker[64];
    if(!headless_mode) return;
    n=read_text("/proc/binder/transactions",capture,sizeof(capture));
    if(n>0) save_file(KIT"/android-binder.log",capture,n);
    for(i=0;i<2;i++) {
        pid=java_process(names[i]);trace_value("Java_wait_dump_PID=",pid);if(pid<=1) continue;
        /* Only the disposable test copy of /data is modified. */
        fd=open_file("/data/anr/traces.txt",O_WRONLY|O_CREAT|O_TRUNC);
        if(fd>=0) {sc(__NR_fchmod,fd,0666,0,0,0,0);close_file(fd);}
        copy(end_marker,"----- end ");number(end_marker+length(end_marker),pid);copy(end_marker+length(end_marker)," -----");
        sc(__NR_kill,pid,3,0,0,0,0);started=clock_ms();
        do {
            wait_ms(250);n=read_text("/data/anr/traces.txt",capture,sizeof(capture));
        } while(clock_ms()-started<15000u && (n<=0 || !contains(capture,end_marker)));
        n=read_text("/data/anr/traces.txt",capture,sizeof(capture));
        if(n>0) save_file(logs[i],capture,n);
    }
}

static void gui_return(void)
{
    int result,n;char marker[80];
    probe_mode=2;sd_ok=1;trace("MK500 GUI A5: stopping Android before returning to factory CE5\n");
    n=read_text(KIT"/return-status.txt",marker,sizeof(marker));if(n<0) marker[0]=0;
    dump_memory();dump_android_logs();
    kill_users(15);wait_ms(1000);kill_users(9);wait_ms(300);
    copy(status_line,"Closing Android; saving SD...");screen();
    save_logs();result=clean_mounts();
    if(result) {console("MK500_ANDROID_GUI_TEST_FAIL: unmount failed\n");copy(status_line,"SD unmount failed. See logs.");screen();for(;;) wait_ms(200);}
    if(headless_mode) {console(marker);console("\n");for(;;) wait_ms(200);}
    sc(__NR_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,LINUX_REBOOT_CMD_RESTART,0,0,0);
    for(;;) wait_ms(200);
}

static void shutdown_test(const char *marker)
{
    save_file(KIT"/return-status.txt",marker,length(marker));sc(__NR_sync,0,0,0,0,0,0);
    if(set_property("sys.mk500.shutdown","1")) fail("Cannot request Android shutdown",-5);
    for(;;) wait_ms(200);
}

static void dump_screen_to(const char *path)
{
    int fd,n;unsigned int left=153600;char *p=capture;
    fd=open_file("/dev/graphics/fb0",O_RDONLY);if(fd<0) fd=open_file("/dev/fb0",O_RDONLY);
    if(fd<0) return;
    n=open_file(path,O_WRONLY|O_CREAT|O_TRUNC);if(n<0) {close_file(fd);return;}
    while(left) {int chunk=left>sizeof(capture)?sizeof(capture):left;int got=read_file(fd,p,chunk);if(got<=0) break;write_all(n,p,got);left-=got;}
    close_file(n);close_file(fd);
}

static void dump_screen(void) {dump_screen_to(KIT"/android-screen.rgb565");}

static void dump_memory(void)
{
    int n;char *ps[]={"ps",0};
    n=read_text("/proc/meminfo",capture,sizeof(capture));
    if(n>0) save_file(KIT"/android-meminfo.log",capture,n);
    command("/system/bin/toolbox",ps,KIT"/android-ps.log",5000);
    dump_storage();
}

static int click_virtual(int x,int y)
{
    if(x==298 && y==18) {
        /* Replay the real first-contact jump which made old M taps drag. */
        if(input_report(300,10,1)) return -5;wait_ms(20);
        if(input_report(289,12,1)) return -5;wait_ms(20);
        if(input_report(286,15,1)) return -5;wait_ms(20);
        if(input_report(287,15,1)) return -5;wait_ms(20);
        if(input_report(287,14,1)) return -5;wait_ms(100);
        if(input_report(287,14,0)) return -5;
    } else {
        if(input_report(x,y,1)) return -5;wait_ms(150);
        if(input_report(x,y,0)) return -5;
    }
    wait_ms(450);return 0;
}

static int click_control(int generation,int x,const char *ack)
{
    char marker[64];unsigned int start;int ready=0;
    trace_value("M_test_panel=",generation);
    if(click_virtual(298,18)) return -5;
    copy(marker,"M panel shown ");number(marker+length(marker),generation);
    start=clock_ms();
    while(clock_ms()-start<10000u) {
        dump_android_logs();
        if(read_log_tail(KIT"/android-logcat.log",capture,sizeof(capture))>0 &&
           line_contains(capture,"MK500Controls",marker)) {ready=1;break;}
        wait_ms(200);
    }
    if(!ready) {trace("M_test_failed=panel did not open\n");return -110;}
    if(click_virtual(x,57)) return -5;
    if(ack) {
        ready=0;start=clock_ms();
        while(clock_ms()-start<10000u) {
            if(read_text("/tmp/mk500-input.log",capture,sizeof(capture))>0 && contains(capture,ack)) {ready=1;break;}
            wait_ms(200);
        }
        if(!ready) {trace("M_test_failed=command was not acknowledged\n");return -110;}
    }
    /* Let WindowManager complete the navigation before the next gesture. */
    wait_ms(1000);return 0;
}

static int validate_controls(void)
{
    char *activity[]={"dumpsys","activity",0};char *ime[]={"dumpsys","input_method",0};
    unsigned int start;int fd,enter,ready=0;
    fd=input_device(MK500_VIRTUAL_INPUT_NAME,O_WRONLY,0);if(fd<0) return fd;
    input_output=fd;
    /* Actual touch events click the overlay, whose FIFO produces Linux key events. */
    if(click_control(1,134,"Navigation=MENU") ||
       click_control(2,81,"Navigation=HOME") ||
       click_control(3,28,"Navigation=BACK")) {close_file(fd);return -5;}
    if(read_text("/tmp/mk500-input.log",capture,sizeof(capture))<=0 ||
       !contains(capture,"Navigation=MENU") || !contains(capture,"Navigation=HOME") || !contains(capture,"Navigation=BACK")) {
        close_file(fd);return -22;
    }
    trace("Touch_navigation_HOME_BACK_MENU=confirmed by overlay clicks and input bridge\n");
    trace("M_initial_contact_jump_navigation=confirmed; 11..14px real hardware jump\n");
    if(click_control(4,186,0)) {close_file(fd);return -5;}
    start=clock_ms();
    while(clock_ms()-start<40000u) {
        command("/system/bin/dumpsys",activity,KIT"/android-activity.log",10000);
        if(read_text(KIT"/android-activity.log",capture,sizeof(capture))>0 &&
           line_contains(capture,"mResumedActivity:","org.mk500.navigation")) {ready=1;break;}
        wait_ms(500);
    }
    if(!ready) {close_file(fd);return -110;}
    trace("Text_input_activity_launched_by_touch=confirmed\n");
    if(click_virtual(160,90)) {close_file(fd);return -5;}
    ready=0;start=clock_ms();
    while(clock_ms()-start<40000u) {
        command("/system/bin/dumpsys",ime,KIT"/android-input-method.log",10000);
        if(read_text(KIT"/android-input-method.log",capture,sizeof(capture))>0 &&
           contains(capture,"mInputShown=true") && contains(capture,"LatinIME")) {ready=1;break;}
        wait_ms(500);
    }
    if(!ready) {close_file(fd);return -110;}
    wait_ms(500);dump_screen_to(KIT"/android-keyboard.rgb565");
    trace("LatinIME_shown_by_touch=confirmed\n");
    /* Go through the raw Enter evdev and bridge, rather than injecting a key
     * into the calibrated device consumed directly by Android. */
    enter=input_device(MK500_ENTER_INPUT_NAME,O_WRONLY,0);
    if(enter<0) {close_file(fd);return enter;}
    input_output=enter;
    if(input_key_edge(KEY_ENTER,1)) {close_file(enter);close_file(fd);return -5;}
    wait_ms(200);
    if(input_key_edge(KEY_ENTER,0)) {close_file(enter);close_file(fd);return -5;}
    close_file(enter);input_output=fd;
    ready=0;start=clock_ms();
    while(clock_ms()-start<10000u) {
        dump_android_logs();
        if(read_log_tail(KIT"/android-logcat.log",capture,sizeof(capture))>0 &&
           line_contains(capture,"MK500Controls","Enter DOWN") &&
           line_contains(capture,"MK500Controls","Enter UP")) {ready=1;break;}
        wait_ms(200);
    }
    if(!ready || read_text("/tmp/mk500-input.log",capture,sizeof(capture))<=0 ||
       !contains(capture,"Physical_Enter=DOWN") || !contains(capture,"Physical_Enter=UP")) {close_file(fd);return -22;}
    trace("Enter_raw_evdev_bridge_Android_DOWN_UP=confirmed\n");
    if(click_control(5,81,"Navigation=HOME")) {close_file(fd);return -5;}
    close_file(fd);input_output=-1;wait_ms(1000);return 0;
}

static int activity_resumed_and_idle(const char *dump,const char *package)
{
    char line[512];int n,matched=0,resumed=0,visible=0;
    while(*dump) {
        n=0;while(*dump && *dump!='\n') {if(n<(int)sizeof(line)-1) line[n++]=*dump;dump++;}
        line[n]=0;if(*dump) dump++;
        if(contains(line,"* Hist #")) {
            if(matched && resumed && visible) return 1;
            matched=contains(line,package);resumed=visible=0;
        } else if(matched) {
            if(contains(line,"state=RESUMED")) resumed=1;
            /* Donut reports visible and idle in this line; nowVisible is a
             * later Android dump field. Idle confirms the client completed
             * the activity launch rather than just accepting the intent. */
            if(contains(line,"fullscreen=true visible=true") && contains(line,"idle=true")) visible=1;
        }
    }
    return matched && resumed && visible;
}

static int validate_memory_pressure(void)
{
    const char *components[]={"com.android.settings/.Settings","com.android.browser/.BrowserActivity",
        "com.android.gesture.builder/.GestureBuilderActivity","com.android.calculator2/.Calculator",
        "com.android.launcher/.Launcher"};
    const char *packages[]={"com.android.settings","com.android.browser","com.android.gesture.builder",
        "com.android.calculator2","com.android.launcher"};
    char *start_app[]={"am","start","-a","android.intent.action.MAIN","-n",0,0};
    char *activity[]={"dumpsys","activity",0};char displayed[160];
    char *events[]={"logcat","-d","-v","time","ActivityManager:I","*:S",0};
    unsigned int start;int i,result,ready,status,ended;long pid;
    if(read_text("/sys/module/lowmemorykiller/parameters/minfree",capture,sizeof(capture))<=0 ||
       !contains(capture,"768,1280,1792,4096,5120,6144")) return -22;
    trace("Memory_policy_64MiB=3,5,7,16,20,24 MiB; foreground and visible apps take priority\n");
    for(i=0;i<5;i++) {
        start_app[5]=(char *)components[i];
        trace("Memory_pressure_app_start=");trace(packages[i]);trace("\n");
        /* Donut's activity dump holds the ActivityManager lock throughout
         * its large formatted output. Repeated dumps delayed real rendering
         * and GC; observe compact launch/draw events in RAM instead. */
        pid=start_command("/system/bin/am",start_app,KIT"/android-memory-stress.log");
        if(pid<0) return pid;
        ready=ended=0;start=clock_ms();
        copy(displayed,"Displayed activity ");copy(displayed+length(displayed),components[i]);
        while(clock_ms()-start<120000u) {
            if(!ended) {
                result=sc(__NR_wait4,pid,(long)&status,1,0,0,0);
                if(result==pid) {ended=1;if(status) break;}
                else if(result<0 && result!=-4) {ended=1;break;}
            }
            result=command("/system/bin/logcat",events,"/tmp/mk500-app-launch.log",5000);
            if(!result && read_text("/tmp/mk500-app-launch.log",capture,sizeof(capture))>0) {
                if(contains(capture,"ANR in process:")) {if(!ended) stop_command(pid);return -5;}
                /* Process creation confirms the launch RPC was delivered.
                 * Reap its temporary Java VM before loading larger libraries. */
                if(i<4 && !ended && line_contains(capture,"Start proc",components[i])) {stop_command(pid);ended=1;}
                if(i<4 && contains(capture,displayed)) {ready=1;break;}
            }
            /* Existing Launcher windows do not always log a fresh draw. The
             * later touch tests also verify the actual Launcher framebuffer. */
            if(i==4 && clock_ms()-start>=2000u) {
                result=command("/system/bin/dumpsys",activity,"/tmp/mk500-app-activity.log",60000);
                if(!result && read_text("/tmp/mk500-app-activity.log",capture,sizeof(capture))>0 &&
                   line_contains(capture,"mResumedActivity:",packages[i])) {
                    if(!ended) {stop_command(pid);ended=1;}
                    if(activity_resumed_and_idle(capture,packages[i])) {ready=1;break;}
                }
            }
            wait_ms(1000);
        }
        if(!ready && !ended) dump_command_wait(pid);
        if(!ended) stop_command(pid);
        if(!ready) {dump_java_waits();return -110;}
        /* Retain the state check, once after the client actually rendered.
         * A cold Browser draw exceeded 60s under the former dump polling. */
        wait_ms(1000);
        result=command("/system/bin/dumpsys",activity,KIT"/android-activity.log",60000);
        if(result || read_text(KIT"/android-activity.log",capture,sizeof(capture))<=0 ||
           !line_contains(capture,"mResumedActivity:",packages[i]) ||
           !activity_resumed_and_idle(capture,packages[i])) {dump_java_waits();return -110;}
        trace("Memory_pressure_app_resumed_and_drawn=");trace(packages[i]);trace("\n");
        trace_value("Memory_pressure_app_start_ms=",clock_ms()-start);dump_android_logs();wait_ms(1000);
    }
    trace("Memory_pressure_app_switching=confirmed; Launcher resumed\n");dump_memory();return 0;
}

static void shutdown_test_by_enter(void)
{
    const char *marker="MK500_ANDROID_GUI_TEST_PASS";int fd;
    trace("Native_Enter_hold_shutdown_test=begin\n");save_logs();
    save_file(KIT"/return-status.txt",marker,length(marker));sc(__NR_sync,0,0,0,0,0,0);
    fd=input_device(MK500_ENTER_INPUT_NAME,O_WRONLY,0);
    if(fd<0) shutdown_test("MK500_ANDROID_GUI_TEST_FAIL: Enter shutdown fixture missing");
    input_output=fd;
    if(input_key_edge(KEY_ENTER,1)) shutdown_test("MK500_ANDROID_GUI_TEST_FAIL: Enter shutdown injection");
    /* The input process must request the shutdown, and gui_return must print
     * PASS only after loop/ext2/FAT have unmounted successfully. */
    for(;;) wait_ms(200);
}

static void gui_monitor(void)
{
    char *services[]={"service","list",0};char *activity[]={"dumpsys","activity",0};
    char *getprop[]={"/system/bin/getprop",0};unsigned int start,last_dump;int sf=0,result,smoke;
    char cmdline[2048];unsigned int overlay_start;int overlay_ready,overlay_retried,overlay_status;
    long overlay_pid;
    char *start_controls[]={"am","broadcast","-a","android.intent.action.BOOT_COMPLETED",
        "-n","org.mk500.navigation/.BootReceiver",0};
    probe_mode=1;sd_ok=1;trace("MK500 Android GUI A5.3 monitor\n");
    gui_browser_prepare();
    smoke=read_text("/proc/cmdline",cmdline,sizeof(cmdline))>0 && contains(cmdline,"mk500.test=sf");
    start=clock_ms();
    while(clock_ms()-start<60000u) {
        result=command("/system/bin/service",services,KIT"/android-services.log",5000);
        if(!result && read_text(KIT"/android-services.log",capture,sizeof(capture))>0 && contains(capture,"SurfaceFlinger")) {sf=1;break;}
        wait_ms(500);
    }
    dump_android_logs();
    if(!sf) {trace("FAILED: SurfaceFlinger did not publish\n");save_logs();if(headless_mode) shutdown_test("MK500_ANDROID_GUI_TEST_FAIL: SurfaceFlinger not published");fail("SurfaceFlinger startup failed",-110);}
    trace("SurfaceFlinger_service=published\n");trace_value("free_RAM_after_SurfaceFlinger_KiB=",free_kib());
    if(smoke) {
        char *animation[]={"/system/bin/setprop","ctl.start","bootanim",0};
        command("/system/bin/toolbox",animation,KIT"/android-bootanimation-start.log",5000);wait_ms(3000);
        dump_screen();dump_android_logs();trace("CHECK_OK: SDK SurfaceFlinger published on single-buffer RGB565\n");save_logs();
        shutdown_test("MK500_ANDROID_SF_TEST_PASS");
    }
    if(headless_mode) {
        result=input_validation_enter_create();
        if(result) shutdown_test("MK500_ANDROID_GUI_TEST_FAIL: Enter evdev fixture");
    }
    set_property("sys.mk500.sf_ready","1");
    start=last_dump=clock_ms();
    while(clock_ms()-start<480000u) {
        gui_browser_prepare();
        if(clock_ms()-last_dump>10000u) {dump_android_logs();dump_memory();last_dump=clock_ms();}
        command("/system/bin/toolbox",getprop,KIT"/android-properties.log",5000);
        if(read_text(KIT"/android-properties.log",properties,sizeof(properties))>0 &&
           (contains(properties,"[sys.boot_completed]: [1]") || contains(properties,"[dev.bootcomplete]: [1]"))) {
            command("/system/bin/dumpsys",activity,KIT"/android-activity.log",10000);
            if(read_text(KIT"/android-activity.log",capture,sizeof(capture))>0 &&
               line_contains(capture,"mResumedActivity:","com.android.launcher") && contains(properties,"[init.svc.bootanim]: [stopped]")) {
                trace("Android_boot_completed=1\nLauncher_resumed=1\nBoot_animation_stopped=1\n");
                /* BOOT_COMPLETED starts the overlay in the app process. This
                 * avoids another standalone Dalvik VM on the 64 MiB device. */
                overlay_ready=0;
                overlay_retried=0;
                overlay_pid=-1;
                overlay_start=clock_ms();
                while(!overlay_ready && clock_ms()-overlay_start<120000u) {
                    dump_android_logs();
                    if(read_log_tail(KIT"/android-logcat.log",capture,sizeof(capture))>0 &&
                       contains(capture,"Touch-only navigation overlay ready")) {overlay_ready=1;break;}
                    if(overlay_pid>1) {
                        result=sc(__NR_wait4,overlay_pid,(long)&overlay_status,1,0,0,0);
                        if(result==overlay_pid || (result<0 && result!=-4)) overlay_pid=-1;
                    }
                    if(!overlay_retried && clock_ms()-overlay_start>=20000u) {
                        /* An updated APK can dexopt past Donut's broadcast
                         * deadline. Retry after the first cache preparation. */
                        trace("Controls_service_retry=BOOT_COMPLETED did not create the overlay\n");
                        overlay_pid=start_command("/system/bin/am",start_controls,KIT"/android-controls-start.log");
                        trace_value("Controls_service_retry_PID=",overlay_pid);overlay_retried=1;
                    }
                    wait_ms(1000);
                }
                if(overlay_pid>1) stop_command(overlay_pid);
                if(!overlay_ready) {
                    trace("FAILED: navigation overlay not ready\n");dump_screen();dump_java_waits();
                    if(headless_mode) shutdown_test("MK500_ANDROID_GUI_TEST_FAIL: navigation overlay not ready");
                    fail("Touchscreen controls not ready",-110);
                }
                if(headless_mode) {
                    gui_storage_drop_readonly_cache();
                    result=validate_memory_pressure();trace_value("memory_pressure_validation_result=",result);
                    if(result) {dump_android_logs();dump_memory();shutdown_test("MK500_ANDROID_GUI_TEST_FAIL: memory-pressure app switching");}
                    result=validate_controls();trace_value("touch_only_validation_result=",result);
                    if(result) {dump_screen();dump_android_logs();dump_memory();shutdown_test("MK500_ANDROID_GUI_TEST_FAIL: touch-only controls");}
                }
                if(!headless_mode) gui_storage_drop_readonly_cache();
                trace_value("free_RAM_after_Launcher_KiB=",free_kib());
                trace("Periodic_SD_diagnostics=disabled; use Logs or clean shutdown\n");
                command("/system/bin/dumpsys",activity,KIT"/android-activity.log",10000);
                dump_screen();dump_android_logs();dump_memory();trace("CHECK_OK: SDK Android Launcher and touch-only controls\n");save_logs();
                if(headless_mode) shutdown_test_by_enter();
                for(;;) wait_ms(60000);
            }
        }
        wait_ms(1000);
    }
    trace("FAILED: Android Launcher did not finish booting\n");dump_screen();dump_android_logs();save_logs();
    if(headless_mode) shutdown_test("MK500_ANDROID_GUI_TEST_FAIL: Launcher timeout");
    fail("Android Launcher startup failed",-110);
}
