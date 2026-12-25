/*
 * Temperature self-heating model, ported from the stock app (QingSnow2App:
 * TRHRunner / TempHumFixEngine / TempFixPart / Timer, reversed 2026-12-22).
 * Included by airdata.c.
 *
 * corrected = raw SHT4x + preheat(on-time) + charging(charge-time, while
 *             charging) + bright(average backlight 0..1000)
 * Each term is a piecewise polynomial in its input x (stock models.ini):
 * on the first segment with x <= pos, value = (w0 + w1*x + w2*x^2 .. + offset)
 * / 1000 °C; past the last pos it stays at the last pos's value.
 * The stock "chargingdone", "discharging", "wifi", "art", "sleep" and
 * "sleeppre" models are all zero and left out.
 * The inputs advance once per poll (stock: every 2 s); the state is saved to
 * /data so a restart or a short reboot does not restart the warm-up.
 */
#include <time.h>

typedef struct { int pos; double w[3]; int pow; double off; } tf_seg_t;
typedef struct { int n; tf_seg_t s[2]; } tf_model_t;

static const tf_model_t TF_PREHEAT = {1, {{3300, {0, -0.45930429}, 1, -0.18001980593342637}}};
static const tf_model_t TF_CHARGING = {2, {{1000, {0, -1.2}, 1, 0}, {4000, {0, -0.4}, 1, -620}}};
static const tf_model_t TF_BRIGHT = {1, {{1000, {0, -3.150909090909091}, 1, -2.7272727}}};

static double tf_calc(const tf_seg_t *s, double x)
{
    double v = s->w[0];
    for (int k = 1; k <= s->pow; k++)
        v += s->w[k] * pow(x, k);       /* stock: w[k] * (x*0.001)^k * 1000^k */
    v += s->off;
    return v / 1000.0;
}

static double tf_adjust(const tf_model_t *m, double x)
{
    for (int i = 0; i < m->n; i++)
        if (x <= m->s[i].pos)
            return tf_calc(&m->s[i], x);
    return tf_calc(&m->s[m->n - 1], m->s[m->n - 1].pos);
}

#define TF_ON_MAX     3300      /* last preheating pos */
#define TF_CHG_MAX    4000      /* last charging pos */
#define TF_DONE_MAX   4000      /* last chargingdone pos */
#define TF_BQ_LEN     720       /* stock brightness queue */

static struct {
    double on, chg;             /* seconds: warm-up and charging */
    int status;                 /* 0 on battery, 1 charging, 2 plugged in and full */
    int bq[TF_BQ_LEN], bq_head, bq_n, bq_ctr;
    long bq_sum;
    int bavg;                   /* average backlight */
    float raw;                  /* last raw temperature */
    struct timespec last;
    int ready, saves;
    double terms[3];            /* preheat, charging, bright: for the log */
} tf;

static void tf_bpush(int b)
{
    if (tf.bq_n >= TF_BQ_LEN) {
        tf.bq_sum -= tf.bq[tf.bq_head];
        tf.bq_head = (tf.bq_head + 1) % TF_BQ_LEN;
        tf.bq_n--;
    }
    tf.bq[(tf.bq_head + tf.bq_n) % TF_BQ_LEN] = b;
    tf.bq_sum += b;
    tf.bq_n++;
}

/* Timer::get_brightness_avg: a sample goes in only on a large swing against
 * the queue's spread or every 5th call, so the window spans ~0.4-2 h. */
static int tf_bright_avg(int b)
{
    if (!tf.bq_n)
        for (int i = 0; i < TF_BQ_LEN / 3 * 2; i++)
            tf_bpush(b);
    if (tf.bq_ctr == 120)
        tf.bq_ctr = 0;
    tf.bq_ctr++;
    int avg = tf.bq_n ? (int)(tf.bq_sum / tf.bq_n) : 0;
    int oldest = tf.bq[tf.bq_head], newest = tf.bq[(tf.bq_head + tf.bq_n - 1) % TF_BQ_LEN];
    float r = oldest == newest ? 0.5f : (float)abs(avg - b) / (float)abs(oldest - newest);
    if (r > 0.7f)
        tf_bpush(b);
    if (r <= 0.3f || tf.bq_ctr % 5 == 0) {
        tf_bpush(b);
        avg = tf.bq_n ? (int)(tf.bq_sum / tf.bq_n) : 0;
    }
    return avg;
}

/* Timer::status_update with the stock duration bookkeeping */
static void tf_status(int st, double dt)
{
    if (st == 1) {
        if (tf.status != 1)     /* calculate_charging_duration */
            tf.chg = (tf.chg != 0 && tf.chg < TF_CHG_MAX) ? 10 : 0;
        tf.chg += dt;
        if (tf.chg > TF_CHG_MAX)
            tf.chg = TF_CHG_MAX;
    } else {
        if (tf.status == 1)     /* calculate_charging_done_duration */
            tf.chg = TF_CHG_MAX;
        tf.chg -= dt * TF_CHG_MAX / TF_DONE_MAX;
        if (tf.chg < 0)
            tf.chg = 0;
    }
    tf.status = st;
}

/* Timer::calculate_turnon_duration: after a restart, walk the warm-up back by
 * how far the sensor has cooled since the state was saved. */
static double tf_restore_on(double saved, float drop)
{
    if (drop >= 0)
        return saved;
    double f = tf_adjust(&TF_PREHEAT, saved);
    if (f - drop >= 0)
        return 0;
    for (int u = 0; u < saved; u += 60)
        if (tf_adjust(&TF_PREHEAT, u) < f - drop)
            return u;
    return saved;
}

#define TF_STATE "/data/qpam/tempfix.state"

static void tf_save(void)
{
    if (access("/data/qpam", W_OK))
        return;
    FILE *f = fopen(TF_STATE ".tmp", "w");
    if (!f)
        return;
    fprintf(f, "time=%ld\non=%.0f\nchg=%.0f\nstatus=%d\nbavg=%d\nraw=%.2f\n",
            (long)time(NULL), tf.on, tf.chg, tf.status, tf.bavg, tf.raw);
    fclose(f);
    rename(TF_STATE ".tmp", TF_STATE);
}

static double tf_uptime(void)
{
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* No saved state (first run): the monitor has been warming up since boot. */
static void tf_load(float raw_now)
{
    FILE *f = fopen(TF_STATE, "r");
    if (!f) {
        tf.on = tf_uptime();
        fprintf(stderr, "airdata: temp model: no saved state, warm-up from uptime %.0f s\n", tf.on);
        return;
    }
    char line[64];
    long t = 0;
    double on = 0, chg = 0;
    int st = 0, bavg = -1;
    float raw = raw_now;
    while (fgets(line, sizeof line, f)) {
        sscanf(line, "time=%ld", &t);
        sscanf(line, "on=%lf", &on);
        sscanf(line, "chg=%lf", &chg);
        sscanf(line, "status=%d", &st);
        sscanf(line, "bavg=%d", &bavg);
        sscanf(line, "raw=%f", &raw);
    }
    fclose(f);
    if (!t) {
        tf.on = tf_uptime();
        return;
    }
    /* saved in this boot (airsvc restarted): the monitor kept running */
    if (time(NULL) - t < tf_uptime())
        tf.on = on + (time(NULL) - t);
    else
        tf.on = tf_restore_on(on, raw_now - raw);
    tf.chg = chg;
    tf.status = st;
    if (bavg >= 0)
        tf_bright_avg(bavg);    /* seeds the queue with the saved average */
    fprintf(stderr, "airdata: temp model restored: on %.0f -> %.0f s (cooled %.2f °C), charge %.0f s, "
            "backlight avg %d\n", on, tf.on, raw - raw_now, chg, bavg);
}

/* raw °C -> corrected °C; backlight 0..1000 (0 = screen off), battery %, plugged in */
static float tf_correct(float raw, int backlight, int battery, int plugged)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!tf.ready) {
        tf.ready = 1;
        tf.last = now;
        tf_load(raw);
    }
    double dt = (now.tv_sec - tf.last.tv_sec) + (now.tv_nsec - tf.last.tv_nsec) / 1e9;
    if (dt < 0 || dt > 60)
        dt = 0;
    tf.last = now;

    int st = !plugged ? 0 : (battery >= 0 && battery < 99) ? 1 : 2;
    tf_status(st, dt);
    tf.on += dt;
    if (tf.on > TF_ON_MAX)
        tf.on = TF_ON_MAX;
    tf.bavg = tf_bright_avg(backlight < 0 ? 0 : backlight);
    tf.raw = raw;

    tf.terms[0] = tf_adjust(&TF_PREHEAT, tf.on);
    tf.terms[1] = tf.status == 1 ? tf_adjust(&TF_CHARGING, tf.chg) : 0;
    tf.terms[2] = tf_adjust(&TF_BRIGHT, tf.bavg);
    if (++tf.saves % 30 == 1)   /* every ~60 s */
        tf_save();
    if (tf.saves % 300 == 1)    /* every ~10 min */
        fprintf(stderr, "airdata: temp %.2f raw %+.2f warm-up(%.0f s) %+.2f charging(%.0f s) "
                "%+.2f backlight(avg %d)\n", raw, tf.terms[0], tf.on, tf.terms[1], tf.chg,
                tf.terms[2], tf.bavg);
    return raw + (float)(tf.terms[0] + tf.terms[1] + tf.terms[2]);
}
