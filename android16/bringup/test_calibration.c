/* Replay contact traces through the same calibrator used on the MK500. GPL-2.0. */
#include "calibration.h"
#include <asm/unistd.h>

static int cases;
static unsigned int now;
static struct touch_calibration c;
#define CHECK(x) do { if(!(x)) return __LINE__; } while(0)

static enum cal_event feed(int pen,int x,int y,unsigned int ms)
{ now+=ms; return cal_step(&c,pen,x,y,now); }

static void start(void)
{
    cal_start(&c,now);
    feed(0,0,0,0); feed(0,0,0,CAL_ARM_MS);
}

static enum cal_event release(int x,int y)
{ feed(0,x,y,20); return feed(0,x,y,CAL_RELEASE_MS); }

static void hold(int x,int y,int noisy_start)
{
    int i,dx,dy;
    feed(1,x,y,20);
    for(i=0;i<25;i++) {
        dx=i<8 && noisy_start?450:i%3-1;
        dy=i<8 && noisy_start?-400:1-i%3;
        feed(1,x+dx,y+dy,20);
    }
}

static int contact_tests(void)
{
    int i,x,y; enum cal_event event;
    /* Normal points with unstable first readings and stable final readings. */
    start();
    for(i=0;i<CAL_POINTS;i++) {
        x=400+cal_target_x[i]*10; y=300+cal_target_y[i]*12;
        hold(x,y,1); CHECK(c.ready && c.point==i);
        feed(0,x,y,20); feed(1,x,y,20); /* False release must not advance. */
        CHECK(c.point==i);
        feed(1,x,y,20); event=release(x,y);
        CHECK(event==(i==4?CAL_SUCCESS:CAL_POINT_SAVED));
        CHECK(c.raw_x[i]>=x-1 && c.raw_x[i]<=x+1 && c.raw_y[i]>=y-1 && c.raw_y[i]<=y+1);
    }
    CHECK(c.max_error<=1); cases++;

    /* Constant ADC values still become ready without repeated evdev changes. */
    start(); hold(2000,1800,0); CHECK(c.ready);
    CHECK(release(2000,1800)==CAL_POINT_SAVED); cases++;

    /* A short correct-position tap is retried on the same target. */
    start(); feed(1,2000,1800,20); feed(1,2000,1800,20);
    CHECK(release(2000,1800)==CAL_RETRY_POINT && c.point==0); cases++;

    /* Movement after an initially stable contact must replace the early sample. */
    start(); hold(1700,1700,0); CHECK(c.ready);
    for(i=0;i<20;i++) feed(1,2200,2000,20);
    CHECK(c.ready && release(2200,2000)==CAL_POINT_SAVED);
    CHECK(c.raw_x[0]==2200 && c.raw_y[0]==2000); cases++;

    /* A drifting contact must not commit a stale green point. */
    start(); hold(2000,1800,0); CHECK(c.ready);
    feed(1,2800,2400,20); CHECK(!c.ready);
    CHECK(release(2800,2400)==CAL_RETRY_POINT && c.point==0); cases++;

    /* Continuously unstable coordinates do not pass the stability gate. */
    start(); feed(1,2000,1800,20);
    for(i=0;i<60;i++) feed(1,2000+(i%2?200:-200),1800+(i%2?200:-200),20);
    CHECK(!c.ready && release(2000,1800)==CAL_RETRY_POINT && c.point==0); cases++;

    /* Starting again while the Calibrate button is down discards its release. */
    cal_start(&c,now);
    for(i=0;i<30;i++) feed(1,3700,3900,20);
    CHECK(c.phase==CAL_ARMING && c.point==0 && !c.ready);
    feed(0,3700,3900,20); feed(0,3700,3900,CAL_ARM_MS);
    CHECK(c.phase==CAL_WAIT_PRESS && c.point==0);
    hold(2000,1800,0); CHECK(release(2000,1800)==CAL_POINT_SAVED);
    CHECK(c.raw_x[0]>=1999 && c.raw_x[0]<=2001); cases++;

    /* Debounced release: one point is recorded only after the full UP interval. */
    start(); hold(2000,1800,0); CHECK(c.ready);
    CHECK(feed(0,2000,1800,20)==CAL_NONE);
    CHECK(feed(0,2000,1800,CAL_RELEASE_MS-1)==CAL_NONE && c.point==0);
    CHECK(feed(0,2000,1800,1)==CAL_POINT_SAVED && c.point==1); cases++;

    /* Invalid coordinates do not become a point; a later valid contact recovers. */
    start(); feed(1,5000,-100,20);
    for(i=0;i<20;i++) feed(1,5000,-100,20);
    CHECK(!c.ready && release(5000,-100)==CAL_RETRY_POINT);
    hold(2000,1800,0); CHECK(release(2000,1800)==CAL_POINT_SAVED); cases++;

    /* Elapsed-time comparisons also work across the 32-bit clock wrap. */
    now=0xffffff00u; start(); hold(2000,1800,0);
    CHECK(c.ready && release(2000,1800)==CAL_POINT_SAVED); cases++;
    return 0;
}

static int fit_tests(void)
{
    int i,j;
    for(j=0;j<3;j++) {
        cal_start(&c,now);
        for(i=0;i<CAL_POINTS;i++) {
            c.raw_x[i]=j==0?400+cal_target_x[i]*10:j==1?3700-cal_target_y[i]*12:3800-cal_target_x[i]*10;
            c.raw_y[i]=j==1?500+cal_target_x[i]*9:300+cal_target_y[i]*12;
        }
        CHECK(cal_fit(&c) && c.max_error<=1); cases++;
    }
    for(i=0;i<CAL_POINTS;i++) c.raw_x[i]=c.raw_y[i]=100;
    CHECK(!cal_fit(&c) && c.error==CAL_ERROR_SINGULAR); cases++;
    for(i=0;i<CAL_POINTS;i++) { c.raw_x[i]=400+cal_target_x[i]*10; c.raw_y[i]=300+cal_target_y[i]*12; }
    c.raw_x[4]=1900;
    CHECK(!cal_fit(&c) && c.error==CAL_ERROR_RESIDUAL); cases++;
    return 0;
}

static void output(const char *text)
{
    int bytes=0;
    register long r0 asm("r0")=1,r1 asm("r1")=(long)text,r2 asm("r2");
    register long r7 asm("r7")=__NR_write;
    while(text[bytes]) bytes++;
    r2=bytes;
    asm volatile("swi 0" : "+r"(r0) : "r"(r1),"r"(r2),"r"(r7) : "memory","cc");
}

int calibration_selftest(void)
{
    int error;
    cases=0; now=0;
    error=contact_tests(); if(!error) error=fit_tests();
    if(error || cases!=15) {
        char line[80]="FAIL calibration self-test at line "; int n=35,i=0; char digits[16];
        if(!error) error=cases;
        do { digits[i++]='0'+error%10; error/=10; } while(error);
        while(i) line[n++]=digits[--i]; line[n++]='\n'; line[n]=0; output(line); return 1;
    }
    output("ARMv5 calibration state-machine self-test passed (15 cases)\n");
    return 0;
}
