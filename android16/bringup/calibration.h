#ifndef MK500_CALIBRATION_H
#define MK500_CALIBRATION_H

#define CAL_POINTS 5
#define CAL_WINDOW 7
#define CAL_SAMPLE_MS 20u
#define CAL_SETTLE_MS 60u
#define CAL_RELEASE_MS 80u
#define CAL_ARM_MS 100u
#define CAL_JITTER_LIMIT 80

enum cal_phase { CAL_ARMING, CAL_WAIT_PRESS, CAL_PRESS, CAL_RELEASE, CAL_FINISHED };
enum cal_event { CAL_NONE, CAL_READY, CAL_UNSTABLE, CAL_RETRY_POINT, CAL_POINT_SAVED, CAL_SUCCESS, CAL_FAILURE };
enum cal_error { CAL_ERROR_NONE, CAL_ERROR_SINGULAR, CAL_ERROR_RANGE, CAL_ERROR_RESIDUAL };

struct touch_calibration {
    enum cal_phase phase;
    enum cal_error error;
    int point, ready, count, cursor, have_up;
    unsigned int press_at, release_at, last_sample_at, held_ms;
    int last_sample_count, last_x, last_y;
    int x[CAL_WINDOW], y[CAL_WINDOW], candidate_x, candidate_y, range_x, range_y;
    int raw_x[CAL_POINTS], raw_y[CAL_POINTS], coefficients[6];
    int residual_x[CAL_POINTS], residual_y[CAL_POINTS], max_error;
};

extern const int cal_target_x[CAL_POINTS], cal_target_y[CAL_POINTS];
void cal_start(struct touch_calibration *c, unsigned int now);
enum cal_event cal_step(struct touch_calibration *c, int pen, int x, int y, unsigned int now);
int cal_fit(struct touch_calibration *c);
int cal_apply_x(const struct touch_calibration *c, int x, int y);
int cal_apply_y(const struct touch_calibration *c, int x, int y);
const char *cal_error_name(enum cal_error error);

#endif
