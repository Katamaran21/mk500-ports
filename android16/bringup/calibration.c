/* Contact settling, stable samples and release debounce. GPL-2.0. */
#include "calibration.h"

const int cal_target_x[CAL_POINTS] = {160,40,40,280,280};
const int cal_target_y[CAL_POINTS] = {132,76,188,188,76};

static int absolute(int x) { return x < 0 ? -x : x; }
static double absolute_double(double x) { return x < 0 ? -x : x; }

void cal_start(struct touch_calibration *c, unsigned int now)
{
    unsigned int i;
    unsigned char *p = (unsigned char *)c;
    for (i = 0; i < sizeof(*c); i++) p[i] = 0;
    c->phase = CAL_ARMING;
    c->release_at = now;
}

static int apply(const int *coefficients, int x, int y)
{
    return ((long long)coefficients[0]*x + (long long)coefficients[1]*y + coefficients[2]) / 65536;
}
int cal_apply_x(const struct touch_calibration *c, int x, int y) { return apply(c->coefficients,x,y); }
int cal_apply_y(const struct touch_calibration *c, int x, int y) { return apply(c->coefficients+3,x,y); }

int cal_fit(struct touch_calibration *c)
{
    double mx = 0, my = 0, mt = 0, mu = 0, xx = 0, yy = 0, xy = 0;
    double xt = 0, yt = 0, xu = 0, yu = 0, dx, dy, dt, du, determinant, a[6], scaled;
    int i, error;
    c->error = CAL_ERROR_NONE; c->max_error = 0;
    for (i=0;i<CAL_POINTS;i++) { mx+=c->raw_x[i]; my+=c->raw_y[i]; mt+=cal_target_x[i]; mu+=cal_target_y[i]; }
    mx/=CAL_POINTS; my/=CAL_POINTS; mt/=CAL_POINTS; mu/=CAL_POINTS;
    /* Center the coordinates before fitting; do not subtract large raw-ADC sums. */
    for (i=0;i<CAL_POINTS;i++) {
        dx=c->raw_x[i]-mx; dy=c->raw_y[i]-my;
        dt=cal_target_x[i]-mt; du=cal_target_y[i]-mu;
        xx+=dx*dx; yy+=dy*dy; xy+=dx*dy;
        xt+=dx*dt; yt+=dy*dt; xu+=dx*du; yu+=dy*du;
    }
    determinant=xx*yy-xy*xy;
    if (xx<1 || yy<1 || determinant<=xx*yy*0.00000001) { c->error=CAL_ERROR_SINGULAR; return 0; }
    a[0]=(xt*yy-yt*xy)/determinant; a[1]=(yt*xx-xt*xy)/determinant;
    a[2]=mt-a[0]*mx-a[1]*my;
    a[3]=(xu*yy-yu*xy)/determinant; a[4]=(yu*xx-xu*xy)/determinant;
    a[5]=mu-a[3]*mx-a[4]*my;
    for (i=0;i<6;i++) {
        scaled=a[i]*65536;
        if (absolute_double(scaled)>2147483000.0) { c->error=CAL_ERROR_RANGE; return 0; }
        c->coefficients[i]=(int)(scaled+(scaled<0?-0.5:0.5));
    }
    for (i=0;i<CAL_POINTS;i++) {
        c->residual_x[i]=cal_apply_x(c,c->raw_x[i],c->raw_y[i])-cal_target_x[i];
        c->residual_y[i]=cal_apply_y(c,c->raw_x[i],c->raw_y[i])-cal_target_y[i];
        error=absolute(c->residual_x[i]); if(error>c->max_error) c->max_error=error;
        error=absolute(c->residual_y[i]); if(error>c->max_error) c->max_error=error;
    }
    if (c->max_error>12) { c->error=CAL_ERROR_RESIDUAL; return 0; }
    return 1;
}

static int median(const int *source)
{
    int v[CAL_WINDOW],i,j,t;
    for(i=0;i<CAL_WINDOW;i++) v[i]=source[i];
    for(i=1;i<CAL_WINDOW;i++) {
        t=v[i]; j=i;
        while(j && v[j-1]>t) { v[j]=v[j-1]; j--; }
        v[j]=t;
    }
    return v[CAL_WINDOW/2];
}

static void sample(struct touch_calibration *c, int x, int y)
{
    int i,min_x=4095,max_x=0,min_y=4095,max_y=0;
    c->last_x=x; c->last_y=y;
    if(x<0 || x>4095 || y<0 || y>4095) { c->ready=0; c->count=0; return; }
    c->x[c->cursor]=x; c->y[c->cursor]=y;
    c->cursor=(c->cursor+1)%CAL_WINDOW;
    if(c->count<CAL_WINDOW) c->count++;
    c->ready=0;
    for(i=0;i<c->count;i++) {
        if(c->x[i]<min_x) min_x=c->x[i]; if(c->x[i]>max_x) max_x=c->x[i];
        if(c->y[i]<min_y) min_y=c->y[i]; if(c->y[i]>max_y) max_y=c->y[i];
    }
    c->range_x=max_x-min_x; c->range_y=max_y-min_y;
    if(c->count==CAL_WINDOW && c->range_x<=CAL_JITTER_LIMIT && c->range_y<=CAL_JITTER_LIMIT) {
        c->candidate_x=median(c->x); c->candidate_y=median(c->y); c->ready=1;
    }
}

enum cal_event cal_step(struct touch_calibration *c, int pen, int x, int y, unsigned int now)
{
    int previous_ready;
    if(c->phase==CAL_FINISHED) return CAL_NONE;
    if(c->phase==CAL_ARMING) {
        if(pen) c->have_up=0;
        else if(!c->have_up) { c->have_up=1; c->release_at=now; }
        else if(now-c->release_at>=CAL_ARM_MS) c->phase=CAL_WAIT_PRESS;
        return CAL_NONE;
    }
    if(c->phase==CAL_WAIT_PRESS) {
        if(pen) {
            c->phase=CAL_PRESS; c->press_at=now; c->last_sample_at=now;
            c->count=c->cursor=c->ready=0;
        }
        return CAL_NONE;
    }
    if(c->phase==CAL_PRESS) {
        if(!pen) { c->phase=CAL_RELEASE; c->release_at=now; return CAL_NONE; }
        if(now-c->press_at<CAL_SETTLE_MS || now-c->last_sample_at<CAL_SAMPLE_MS) return CAL_NONE;
        c->last_sample_at=now; previous_ready=c->ready;
        sample(c,x,y);
        if(c->ready!=previous_ready) return c->ready?CAL_READY:CAL_UNSTABLE;
        return CAL_NONE;
    }
    if(pen) {
        /* A short UP/DOWN pair stays on this target and refreshes its samples. */
        c->phase=CAL_PRESS;
        if(now-c->press_at<CAL_SETTLE_MS || now-c->last_sample_at<CAL_SAMPLE_MS) return CAL_NONE;
        previous_ready=c->ready; sample(c,x,y); c->last_sample_at=now;
        if(c->ready!=previous_ready) return c->ready?CAL_READY:CAL_UNSTABLE;
        return CAL_NONE;
    }
    if(now-c->release_at<CAL_RELEASE_MS) return CAL_NONE;
    c->held_ms=c->release_at-c->press_at;
    c->last_sample_count=c->count;
    c->phase=CAL_WAIT_PRESS;
    if(!c->ready) { c->count=c->cursor=0; return CAL_RETRY_POINT; }
    c->raw_x[c->point]=c->candidate_x; c->raw_y[c->point]=c->candidate_y;
    c->ready=0;
    if(++c->point<CAL_POINTS) return CAL_POINT_SAVED;
    c->phase=CAL_FINISHED;
    return cal_fit(c)?CAL_SUCCESS:CAL_FAILURE;
}

const char *cal_error_name(enum cal_error error)
{
    switch(error) {
    case CAL_ERROR_NONE: return "none";
    case CAL_ERROR_SINGULAR: return "duplicate points or a stuck ADC axis";
    case CAL_ERROR_RANGE: return "calibration coefficients out of range";
    case CAL_ERROR_RESIDUAL: return "point residual exceeds 12 pixels";
    }
    return "unknown";
}
