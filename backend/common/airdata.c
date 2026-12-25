/* airdata — see airdata.h */
#define _GNU_SOURCE
#include "airdata.h"
#include "sensors_i2c.h"
#include "third_party/sensirion_gas_index/sensirion_gas_index_algorithm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------------------------------------------------------------- colours */
#define C_GREEN    0x00e400
#define C_DKGREEN  0x007200
#define C_YELLOW   0x806b00
#define C_ORANGE   0x804000
#define C_RED      0x800000
#define C_PURPLE   0x660032
#define C_MAROON   0x3f0011
#define C_CYAN     0x00e5ff
#define C_BLUE     0x2979ff

/* ------------------------------------------------------------ band tables */
static const air_band_t b_tvoc[] = {
    {0, "Excellent", C_DKGREEN}, {3, "Good", C_DKGREEN}, {37, "Slightly high", C_YELLOW},
    {120, "High", C_RED}, {293, "Very high", C_MAROON},
};
static const air_band_t b_co2[] = {
    {400, "Normal", C_GREEN}, {1000, "Slightly high", C_YELLOW},
    {2000, "High", C_RED}, {3000, "Very high", C_MAROON},
};
static const air_band_t b_noise[] = {
    {0, "Low", C_GREEN}, {50, "Moderate", C_YELLOW}, {70, "High", C_ORANGE},
};
static const air_band_t b_pm25[] = {
    {0, "Good", C_GREEN}, {9, "Moderate", C_YELLOW}, {35, "Slightly unhealthy", C_ORANGE},
    {55, "Unhealthy", C_RED}, {125, "Very unhealthy", C_PURPLE}, {225, "Hazardous", C_MAROON},
};
static const air_band_t b_pm10[] = {
    {0, "Good", C_GREEN}, {54, "Moderate", C_YELLOW}, {154, "Slightly unhealthy", C_ORANGE},
    {254, "Unhealthy", C_RED}, {354, "Very unhealthy", C_PURPLE}, {424, "Hazardous", C_MAROON},
};
/* PM grading by standard (Settings > Air readings > Grading standard). The US
 * tables above are EPA AQI (2024); CN = GB 3095-2012 IAQI breakpoints (24 h);
 * EU = EEA European Air Quality Index. */
static const air_band_t b_pm25_cn[] = {
    {0, "Excellent", C_GREEN}, {35, "Good", C_YELLOW}, {75, "Lightly polluted", C_ORANGE},
    {115, "Moderately polluted", C_RED}, {150, "Heavily polluted", C_PURPLE}, {250, "Severely polluted", C_MAROON},
};
static const air_band_t b_pm10_cn[] = {
    {0, "Excellent", C_GREEN}, {50, "Good", C_YELLOW}, {150, "Lightly polluted", C_ORANGE},
    {250, "Moderately polluted", C_RED}, {350, "Heavily polluted", C_PURPLE}, {420, "Severely polluted", C_MAROON},
};
static const air_band_t b_pm25_eu[] = {
    {0, "Good", C_GREEN}, {10, "Fair", C_DKGREEN}, {20, "Moderate", C_YELLOW},
    {25, "Poor", C_ORANGE}, {50, "Very poor", C_RED}, {75, "Extremely poor", C_PURPLE},
};
static const air_band_t b_pm10_eu[] = {
    {0, "Good", C_GREEN}, {20, "Fair", C_DKGREEN}, {40, "Moderate", C_YELLOW},
    {50, "Poor", C_ORANGE}, {100, "Very poor", C_RED}, {150, "Extremely poor", C_PURPLE},
};
/* Comfort scales (approximation of the stock wording; comfort zone after
 * ASHRAE-55 winter: 20-24 °C / 30-60 %RH, summer 23-26 °C / 25-60 %RH). */
static const air_band_t b_temp[] = {
    {-99, "Low", C_BLUE}, {18, "Slightly low", C_CYAN}, {20.5f, "Comfortable", C_GREEN},
    {26.5f, "Slightly high", C_YELLOW}, {28, "High", C_RED},
};
static const air_band_t b_humi[] = {
    {0, "Very dry", C_YELLOW}, {20, "Dry", C_YELLOW}, {30, "Comfortable", C_GREEN},
    {60, "Wet", C_CYAN}, {80, "Very wet", C_BLUE},
};
static const air_band_t b_pmv[] = {
    {-99, "Cold", C_BLUE}, {-2.5f, "Cool", C_CYAN}, {-1.5f, "Comfortable", C_GREEN},
    {1.5f, "Warm", C_YELLOW}, {2.5f, "Hot", C_RED},
};

/* sea-level pressure, hPa (what weather stations and most weather sensors report) */
static const air_band_t b_press[] = {
    {0, "Very low", C_ORANGE}, {980, "Low", C_YELLOW}, {1000, "Normal", C_GREEN},
    {1025, "High", C_YELLOW}, {1040, "Very high", C_ORANGE},
};

#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))

static air_info_t infos[AIR_COUNT] = {
    [AIR_TEMP]  = {"temp", "Temp", "Temp & RH", "°C", 1, "table_temp_data", "table_temp_daily",
                   N(b_temp), b_temp, "* Reference to ASHRAE-55"},
    [AIR_HUMI]  = {"humi", "RH", "Temp & RH", "%", 1, "table_humi_data", "table_humi_daily",
                   N(b_humi), b_humi, "* Reference to ASHRAE-55"},
    [AIR_CO2]   = {"co2", "CO2", "CO2", "ppm", 0, "table_co2e_data", "table_co2_daily",
                   N(b_co2), b_co2, "* Reference to China Standard GB/T 18883-2022"},
    [AIR_NOISE] = {"noise", "Noise", "Noise", "dB", 0, "table_noise_data", "table_noise_daily",
                   N(b_noise), b_noise, NULL},
    [AIR_PM25]  = {"pm25", "PM2.5", "PM2.5", "µg/m³", 0, "table_pm25_data", "table_pm25_daily",
                   N(b_pm25), b_pm25, "* Reference to US EPA AQI"},
    [AIR_PM10]  = {"pm10", "PM10", "PM10", "µg/m³", 0, "table_pm10_data", "table_pm10_daily",
                   N(b_pm10), b_pm10, "* Reference to US EPA AQI"},
    [AIR_TVOC]  = {"tvoc", "eTVOC", "eTVOC", "VOC Index", 0, "table_tvoc_data", "table_tvoc_daily",
                   N(b_tvoc), b_tvoc, "* Reference to China Standard GB/T 18883-2022"},
    [AIR_PMV]   = {"pmv", "PMV", "PMV", "", 0, "table_pmv_data", "table_pmv_daily",
                   N(b_pmv), b_pmv, "* Predicted Mean Vote, ISO 7730"},
    [AIR_PRESS] = {"press", "Pressure", "Pressure", "hPa", 0, "table_press_data", "table_press_daily",
                   N(b_press), b_press, "* Sea-level pressure, as weather stations report it. A sensor that "
                   "reports the pressure at its own height reads about 12 hPa (9 mmHg) less per 100 m of altitude."},
    [AIR_OTEMP] = {"otemp", "Outdoor", "Outdoor", "°C", 1, "table_otemp_data", "table_otemp_daily",
                   N(b_temp), b_temp, NULL},
    [AIR_OHUMI] = {"ohumi", "Outdoor RH", "Outdoor", "%", 1, "table_ohumi_data", "table_ohumi_daily",
                   N(b_humi), b_humi, NULL},
};

const air_info_t *air_info(air_sensor_t s)
{
    return (s >= 0 && s < AIR_COUNT) ? &infos[s] : NULL;
}

int air_level(air_sensor_t s, float v)
{
    const air_info_t *in = air_info(s);
    int lvl = 0;
    if (!in || !in->bands)
        return 0;
    for (int i = 0; i < in->nbands; i++)
        if (v >= in->bands[i].lo)
            lvl = i;
    return lvl;
}

const char *air_level_text(air_sensor_t s, float v)
{
    const air_info_t *in = air_info(s);
    return in && in->bands ? in->bands[air_level(s, v)].name : "";
}

uint32_t air_level_color(air_sensor_t s, float v)
{
    const air_info_t *in = air_info(s);
    return in && in->bands ? in->bands[air_level(s, v)].color : 0xffffff;
}

void air_format(air_sensor_t s, const air_reading_t *r, char *buf, int len)
{
    if (!r->valid) {
        snprintf(buf, len, "--");
        return;
    }
    if (s == AIR_PMV)
        snprintf(buf, len, "%d", (int)lroundf(r->value));
    else
        snprintf(buf, len, "%.*f", infos[s].decimals, r->value);
}

/* ---------------------------------------------------------------- sysfs */
static char g_root[256] = "";
static char g_db[512] = "/data/etc/Snow2.db";
static sqlite3 *g_sql;
static float g_toff;             /* extra temperature offset, °C (AIR_TEMP_OFFSET; the model does the rest) */
static float g_uoff_t, g_uoff_h; /* user offsets (Settings), °C and %RH */
static int g_own;                /* 1: our own history DB (/data/qpam/air.db), recorded here */
static air_reading_t g_last[AIR_COUNT];
static int g_bl_orig = -1;

static int read_file(const char *rel, char *buf, int len)
{
    char path[512];
    snprintf(path, sizeof(path), "%s%s", g_root, rel);
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    int n = (int)fread(buf, 1, len - 1, f);
    fclose(f);
    if (n < 0)
        n = 0;
    buf[n] = 0;
    return n;
}

static int write_file(const char *rel, const char *val)
{
    char path[512];
    snprintf(path, sizeof(path), "%s%s", g_root, rel);
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fputs(val, f);
    fclose(f);
    return 0;
}

/* "key1=12,key2=34" -> value of key, returns 0 if found */
static int kv(const char *s, const char *key, long *out)
{
    size_t kl = strlen(key);
    for (const char *p = s; (p = strstr(p, key)); p += kl) {
        if ((p == s || p[-1] == ',' || p[-1] == ' ' || p[-1] == '\n') && p[kl] == '=') {
            *out = strtol(p + kl + 1, NULL, 10);
            return 0;
        }
    }
    return -1;
}

#define I2C "/sys/bus/i2c/devices/"

/* Saturation vapour pressure, hPa (Magnus). */
static float psat(float t) { return 6.112f * expf(17.62f * t / (243.12f + t)); }

#include "tempfix.inc.c"

/* Fanger PMV (ISO 7730) with indoor defaults: met 1.1, clo 1.0 (winter),
 * air speed 0.1 m/s, mean radiant temperature = air temperature. */
static float pmv_calc(float ta, float rh)
{
    const float met = 1.1f, clo = 1.0f, vel = 0.1f, tr = ta;
    float pa = rh * 10.0f * expf(16.6536f - 4030.183f / (ta + 235.0f));
    float icl = 0.155f * clo, m = met * 58.15f, w = 0, mw = m - w;
    float fcl = icl <= 0.078f ? 1.0f + 1.29f * icl : 1.05f + 0.645f * icl;
    float hcf = 12.1f * sqrtf(vel), taa = ta + 273, tra = tr + 273;
    float tcla = taa + (35.5f - ta) / (3.5f * icl + 0.1f);
    float p1 = icl * fcl, p2 = p1 * 3.96f, p3 = p1 * 100, p4 = p1 * taa;
    float p5 = 308.7f - 0.028f * mw + p2 * powf(tra / 100, 4);
    float xn = tcla / 100, xf = tcla / 50, hc = hcf;
    for (int i = 0; i < 150 && fabsf(xn - xf) > 0.00015f; i++) {
        xf = (xf + xn) / 2;
        float hcn = 2.38f * powf(fabsf(100 * xf - taa), 0.25f);
        hc = hcf > hcn ? hcf : hcn;
        xn = (p5 + p4 * hc - p2 * powf(xf, 4)) / (100 + p3 * hc);
    }
    float tcl = 100 * xn - 273;
    float hl1 = 3.05e-3f * (5733 - 6.99f * mw - pa);
    float hl2 = mw > 58.15f ? 0.42f * (mw - 58.15f) : 0;
    float hl3 = 1.7e-5f * m * (5867 - pa), hl4 = 0.0014f * m * (34 - ta);
    float hl5 = 3.96f * fcl * (powf(xn, 4) - powf(tra / 100, 4));
    float hl6 = fcl * hc * (tcl - ta);
    float ts = 0.303f * expf(-0.036f * m) + 0.028f;
    return ts * (mw - hl1 - hl2 - hl3 - hl4 - hl5 - hl6);
}

static const char *OWN_TABLES[] = {"temp", "humi", "co2e", "noise", "pm25", "pm10", "tvoc", "pmv", "press", "otemp", "ohumi"};
static const char *OWN_DAILY[] = {"temp", "humi", "co2", "noise", "pm25", "pm10", "tvoc", "pmv", "press",
                                    "otemp", "ohumi"};
static void db_open_own(void)
{
    mkdir("/data/qpam", 0755);
    if (sqlite3_open_v2(g_db, &g_sql, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
        fprintf(stderr, "airdata: cannot open %s: %s\n", g_db, sqlite3_errmsg(g_sql));
        sqlite3_close(g_sql);
        g_sql = NULL;
        return;
    }
    sqlite3_busy_timeout(g_sql, 200);
    sqlite3_exec(g_sql, "pragma journal_mode=wal; pragma synchronous=normal;", NULL, NULL, NULL);
    for (int i = 0; i < AIR_COUNT; i++) {
        char q[256];
        snprintf(q, sizeof q, "create table if not exists table_%s_data(timeStamp integer primary key, value real);"
                 "create table if not exists table_%s_daily(date text primary key, timeStamp integer, maxValue real, minValue real);",
                 OWN_TABLES[i], OWN_DAILY[i]);
        sqlite3_exec(g_sql, q, NULL, NULL, NULL);
    }
    g_own = 1;
    fprintf(stderr, "airdata: history in %s\n", g_db);
}

static void db_open(void)
{
    if (g_sql)
        return;
    struct stat st;
    if (stat(g_db, &st) && !getenv("AIR_DB") && !access("/data", W_OK)) {
        snprintf(g_db, sizeof g_db, "/data/qpam/air.db");    /* no stock DB: record our own */
        db_open_own();
        return;
    }
    char uri[600];
    snprintf(uri, sizeof(uri), "file:%s?mode=ro", g_db);
    if (sqlite3_open_v2(uri, &g_sql, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL) != SQLITE_OK) {
        fprintf(stderr, "airdata: cannot open %s: %s\n", g_db, sqlite3_errmsg(g_sql));
        sqlite3_close(g_sql);
        g_sql = NULL;
        return;
    }
    sqlite3_busy_timeout(g_sql, 200);
}

/* Last value the stock app stored, used for eTVOC (its index scale is
 * Qingping's own) and to seed values before the first good reading. */
static int db_latest(const char *table, float *v, time_t *t)
{
    if (!g_sql)
        return -1;
    char q[160];
    sqlite3_stmt *st;
    snprintf(q, sizeof(q), "select value,timeStamp from %s order by timeStamp desc limit 1", table);
    if (sqlite3_prepare_v2(g_sql, q, -1, &st, NULL) != SQLITE_OK)
        return -1;
    int rc = -1;
    if (sqlite3_step(st) == SQLITE_ROW) {
        *v = (float)sqlite3_column_double(st, 0);
        *t = (time_t)sqlite3_column_int64(st, 1);
        rc = 0;
    }
    sqlite3_finalize(st);
    return rc;
}

/* Stock kernel: Qingping's sensor drivers in sysfs. Our 6.1 kernel has none:
 * then the sensors are read directly over i2c-dev (sensors_i2c.c). */
static int g_si = -1;                   /* -1 undecided, 0 sysfs, 1 i2c-dev */
static GasIndexAlgorithmParams g_voc;   /* Sensirion VOC index from SGP40 raw */
#define AIR_POLL_S 2.0f                 /* the UIs poll every 2 s */
/*
 * Qingping's eTVOC, from the Sensirion VOC index (stock app TVOCAPI::updateValue,
 * reversed 2026-12-13): index -> Sensirion's ethanol-equivalent TVOC in µg/m³
 * ((ln(501 - idx) - 6.24) * -2215.4), * 0.8, square-root compressed above 218
 * (sqrt(x/200) * 200), then back through the same curve to an index; rounded,
 * clamped 0..500. Index 100 (typical air) -> 52, matching stock's history.
 */
static float qp_etvoc(int idx)
{
    double v = idx > 500 ? 500 : idx;
    double x = (log(501.0 - v) - 6.24) * -2215.4 * 0.8;
    if (x > 218)
        x = sqrt(x / 200) * 200;
    double r = floor(501.0 - exp(x / -2215.4 + 6.24) + 0.5);
    return (float)(r < 0 ? 0 : r > 500 ? 500 : r);
}

static int use_si(void)
{
    if (g_si < 0) {
        char b[8];
        g_si = read_file(I2C "1-0044/temperature_shtv4_read", b, sizeof(b)) > 0 ? 0 : !si_open();
        if (g_si == 1)
            GasIndexAlgorithm_init_with_sampling_interval(&g_voc, GasIndexAlgorithm_ALGORITHM_TYPE_VOC,
                                                          AIR_POLL_S);
        fprintf(stderr, "airdata: sensors via %s\n", g_si ? "i2c-dev" : "stock sysfs");
    }
    return g_si == 1;
}

static int raw_temp(float *t, float *h)
{
    char b[128];
    long tv, hv;
    if (use_si())
        return si_sht4x(t, h);
    if (read_file(I2C "1-0044/temperature_shtv4_read", b, sizeof(b)) <= 0 ||
        kv(b, "temperature", &tv) || kv(b, "humidity", &hv))
        return -1;
    *t = tv / 10.0f;
    *h = hv / 10.0f;
    return 0;
}

int air_init(void)
{
    const char *e;
    if ((e = getenv("AIR_SYSROOT")))
        snprintf(g_root, sizeof(g_root), "%s", e);
    if ((e = getenv("AIR_DB")))
        snprintf(g_db, sizeof(g_db), "%s", e);
    else if (g_root[0])
        snprintf(g_db, sizeof(g_db), "%s/data/etc/Snow2.db", g_root);
    db_open();

    /* Seed every reading from the stock app's last stored values. */
    static const air_sensor_t seed[] = {AIR_TEMP, AIR_HUMI, AIR_CO2, AIR_NOISE,
                                        AIR_PM25, AIR_PM10, AIR_TVOC, AIR_PMV};
    for (unsigned i = 0; i < sizeof(seed) / sizeof(seed[0]); i++) {
        float v;
        time_t t;
        if (!db_latest(infos[seed[i]].db_table, &v, &t)) {
            g_last[seed[i]].value = v;
            g_last[seed[i]].valid = 1;
        }
    }

    /* Temperature: the stock self-heating model (tempfix.inc.c), plus an
     * optional fixed extra offset for testing. */
    if ((e = getenv("AIR_TEMP_OFFSET")))
        g_toff = strtof(e, NULL);
    fprintf(stderr, "airdata: temp model on, extra offset %.2f °C\n", g_toff);

    char b[32];
    if (read_file("/sys/class/backlight/backlight/brightness", b, sizeof(b)) > 0)
        g_bl_orig = atoi(b);
    return 0;
}

void air_poll_power(air_snapshot_t *o)
{
    char b[32];
    o->battery = -1;
    if (read_file("/sys/class/power_supply/battery/capacity", b, sizeof(b)) > 0)
        o->battery = atoi(b);
    o->charging = 0;
    if (read_file("/sys/class/power_supply/usb/online", b, sizeof(b)) > 0 && atoi(b))
        o->charging = 1;
    if (read_file("/sys/class/power_supply/ac/online", b, sizeof(b)) > 0 && atoi(b))
        o->charging = 1;
}

void air_poll(air_snapshot_t *o)
{
    char b[256];
    long v;
    float t, h;

    memset(o, 0, sizeof(*o));
    o->lux = -1;		/* no light reading (auto-brightness then holds) */
    o->stamp = time(NULL);
    air_poll_power(o);

    if (!raw_temp(&t, &h)) {
        int bl = -1;
        if (read_file("/sys/class/backlight/backlight/brightness", b, sizeof(b)) > 0)
            bl = atoi(b);
        float tc = tf_correct(t, bl, o->battery, o->charging) + g_toff;
        /* keep absolute humidity: RH scales with the saturation pressure */
        float hc = h * psat(t) / psat(tc);
        tc += g_uoff_t;
        hc += g_uoff_h;
        if (hc > 100)
            hc = 100;
        if (hc < 0)
            hc = 0;
        g_last[AIR_TEMP] = (air_reading_t){tc, 1};
        g_last[AIR_HUMI] = (air_reading_t){hc, 1};
        g_last[AIR_PMV] = (air_reading_t){pmv_calc(tc, hc), 1};
    }
    if (use_si()) {
        int co2, p1, p25, p10;
        float lux;
        if (!si_scd40(&co2, NULL, NULL) && co2 > 0 && co2 < 40000)
            g_last[AIR_CO2] = (air_reading_t){(float)co2, 1};
        if (!si_pm(&p1, &p25, &p10, NULL) && p25 < 1000 && p10 < 1000) {
            g_last[AIR_PM25] = (air_reading_t){(float)p25, 1};
            g_last[AIR_PM10] = (air_reading_t){(float)p10, 1};
        }
        if (!si_opt3004(&lux))
            o->lux = lux;
        /* VOC: raw ticks, compensated with the raw (uncompensated) SHT4x values
         * the sensor itself sees; index is 0 during the algorithm's 45 s
         * blackout; shown as Qingping's eTVOC (qp_etvoc). */
        int sraw, idx;
        float rt, rh;
        if (!si_sht4x(&rt, &rh) && !si_sgp40_raw(rt, rh, &sraw)) {
            GasIndexAlgorithm_process(&g_voc, sraw, &idx);
            if (idx > 0)
                g_last[AIR_TVOC] = (air_reading_t){qp_etvoc(idx), 1};
        }
    } else if (read_file(I2C "1-0062/co2_scd40_read", b, sizeof(b)) > 0 && !kv(b, "co2_ppm", &v) &&
        v > 0 && v < 40000)
        g_last[AIR_CO2] = (air_reading_t){(float)v, 1};
    if (!use_si() && read_file(I2C "3-0012/pm_9500_read", b, sizeof(b)) > 0) {
        if (!kv(b, "pm25", &v) && v >= 0 && v < 1000)
            g_last[AIR_PM25] = (air_reading_t){(float)v, 1};
        if (!kv(b, "pm10", &v) && v >= 0 && v < 1000)
            g_last[AIR_PM10] = (air_reading_t){(float)v, 1};
    }
    /* ours: qpam-noise.service (tmpfs); stock: analyze_noise.sh */
    if (read_file("/run/qpam/noise_level", b, sizeof(b)) > 0 ||
        read_file("/data/etc/tmp/noise_level", b, sizeof(b)) > 0) {
        float n = strtof(b, NULL);
        if (n > 0 && n < 140)
            g_last[AIR_NOISE] = (air_reading_t){n, 1};
    }
    if (!use_si() && read_file(I2C "1-0045/light_opt3004_read", b, sizeof(b)) > 0 && !kv(b, "light", &v))
        o->lux = (float)v;

    memcpy(o->r, g_last, sizeof(g_last));
    o->wifi = 0;
    if (read_file("/sys/class/net/wlan0/operstate", b, sizeof(b)) > 0 && !strncmp(b, "up", 2))
        o->wifi = 4;
}

int air_get_brightness(void)
{
    char b[32];
    if (read_file("/sys/class/backlight/backlight/brightness", b, sizeof(b)) <= 0)
        return 75;
    return atoi(b) / 10;
}

void air_set_brightness(int pct)
{
    char b[16];
    if (pct < 5)
        pct = 5;
    if (pct > 100)
        pct = 100;
    snprintf(b, sizeof(b), "%d", pct * 10);
    write_file("/sys/class/backlight/backlight/brightness", b);
}

int air_get_backlight(void)
{
    char b[32];
    if (read_file("/sys/class/backlight/backlight/brightness", b, sizeof(b)) <= 0)
        return -1;
    return atoi(b);
}

void air_set_backlight(int v)
{
    char b[16];
    snprintf(b, sizeof(b), "%d", v < 1 ? 1 : v > 1000 ? 1000 : v);
    write_file("/sys/class/backlight/backlight/brightness", b);
}

float air_read_lux(void)
{
    char b[64];
    long v;
    float lux;
    if (use_si())
        return si_opt3004(&lux) ? -1 : lux;
    if (read_file(I2C "1-0045/light_opt3004_read", b, sizeof(b)) > 0 && !kv(b, "light", &v))
        return (float)v;
    return -1;
}

void air_shutdown(void)
{
    if (tf.ready)
        tf_save();
    if (g_bl_orig >= 0) {
        char b[16];
        snprintf(b, sizeof(b), "%d", g_bl_orig);
        write_file("/sys/class/backlight/backlight/brightness", b);
    }
    if (g_sql)
        sqlite3_close(g_sql);
    g_sql = NULL;
    if (g_si == 1)
        si_close();
}

/* -------------------------------------------------------------- history */
int air_history_hourly(air_sensor_t s, air_point_t *out, int max)
{
    if (max > 24)
        max = 24;
    time_t now = time(NULL);
    time_t end = now - now % 3600 + 3600;     /* end of the current hour */
    time_t start = end - (time_t)max * 3600;
    double sum[24] = {0};
    int cnt[24] = {0};

    for (int i = 0; i < max; i++)
        out[i] = (air_point_t){start + (time_t)i * 3600, 0, 0, 0};
    if (!g_sql)
        return max;

    char q[200];
    sqlite3_stmt *st;
    snprintf(q, sizeof(q), "select timeStamp,value from %s where timeStamp>=? and timeStamp<?",
             infos[s].db_table);
    if (sqlite3_prepare_v2(g_sql, q, -1, &st, NULL) != SQLITE_OK)
        return max;
    sqlite3_bind_int64(st, 1, start);
    sqlite3_bind_int64(st, 2, end);
    while (sqlite3_step(st) == SQLITE_ROW) {
        int i = (int)((sqlite3_column_int64(st, 0) - start) / 3600);
        if (i >= 0 && i < max) {
            sum[i] += sqlite3_column_double(st, 1);
            cnt[i]++;
        }
    }
    sqlite3_finalize(st);
    for (int i = 0; i < max; i++)
        if (cnt[i]) {
            out[i].v = out[i].vmin = (float)(sum[i] / cnt[i]);
            out[i].valid = 1;
        }
    /* the live reading counts for the current hour */
    if (g_last[s].valid && !cnt[max - 1]) {
        out[max - 1].v = out[max - 1].vmin = g_last[s].value;
        out[max - 1].valid = 1;
    }
    return max;
}

int air_history_daily(air_sensor_t s, air_point_t *out, int max)
{
    if (max > 30)
        max = 30;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    time_t today = mktime(&tm);

    for (int i = 0; i < max; i++) {
        struct tm d = tm;
        d.tm_mday -= max - 1 - i;
        out[i] = (air_point_t){mktime(&d), 0, 0, 0};
    }
    if (!g_sql)
        return max;
    char q[200];
    sqlite3_stmt *st;
    snprintf(q, sizeof(q), "select date,maxValue,minValue from %s where timeStamp>=?",
             infos[s].db_daily);
    if (sqlite3_prepare_v2(g_sql, q, -1, &st, NULL) != SQLITE_OK)
        return max;
    sqlite3_bind_int64(st, 1, out[0].t - 86400);
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char *ds = (const char *)sqlite3_column_text(st, 0);
        struct tm d = {0};
        if (!ds || sscanf(ds, "%d-%d-%d", &d.tm_year, &d.tm_mon, &d.tm_mday) != 3)
            continue;
        d.tm_year -= 1900;
        d.tm_mon -= 1;
        d.tm_isdst = -1;
        time_t dt = mktime(&d);
        int i = max - 1 - (int)lround(difftime(today, dt) / 86400.0);
        if (i >= 0 && i < max) {
            out[i].v = (float)sqlite3_column_double(st, 1);
            out[i].vmin = (float)sqlite3_column_double(st, 2);
            out[i].valid = 1;
        }
    }
    sqlite3_finalize(st);
    return max;
}

/* ---------------------------------------------------------- texts */
const char *air_about(air_sensor_t s)
{
    switch (s) {
    case AIR_CO2:
        return "Carbon dioxide builds up when people breathe in a closed room. "
               "Above about 1000 ppm many people feel drowsy; open a window or "
               "turn on ventilation.";
    case AIR_PM25:
        return "Fine particles smaller than 2.5 µm come from cooking, candles, "
               "smoke and outdoor pollution. They reach deep into the lungs.";
    case AIR_PM10:
        return "Coarse particles up to 10 µm: dust, pollen and mould spores.";
    case AIR_NOISE:
        return "Sustained noise above about 50 dB makes it harder to "
               "concentrate and to sleep.";
    case AIR_PRESS:
        return "Air pressure follows the weather: falling pressure usually brings "
               "clouds, wind and rain, rising pressure settled weather. Some people "
               "feel fast drops as headaches or aching joints.";
    case AIR_TVOC:
        return "The VOC index tracks volatile organic compounds from paints, "
               "cleaning products, furniture and cooking, relative to the "
               "room's usual level.";
    default:
        return "";
    }
}


/* Value range mapped onto a history chart's bar track. */
void air_history_range(air_sensor_t s, const air_point_t *p, int n, int daily, float *lo, float *hi)
{
    float mx = -1e9f, mn = 1e9f;
    for (int i = 0; i < n; i++)
        if (p[i].valid) {
            float a = daily ? p[i].vmin : p[i].v;
            if (p[i].v > mx) mx = p[i].v;
            if (a < mn) mn = a;
        }
    if (mx < mn) { mx = 1; mn = 0; }
    switch (s) {
    case AIR_PMV:   *lo = -3; *hi = 3; break;
    case AIR_TEMP:
    case AIR_OTEMP: *lo = floorf(mn) - 4; *hi = ceilf(mx) + 1; break;
    case AIR_HUMI:
    case AIR_OHUMI: *lo = 0; *hi = 100; break;
    case AIR_CO2:   *lo = 300; *hi = fmaxf(1200, mx * 1.15f); break;
    case AIR_NOISE: *lo = 20; *hi = fmaxf(70, mx * 1.15f); break;
    case AIR_PRESS: *lo = floorf(mn) - 10; *hi = fmaxf(ceilf(mx) + 4, *lo + 30); break;
    default:        *lo = 0; *hi = fmaxf(20, mx * 1.25f); break;
    }
}

/* ----------------------------------------------------- options + recording */
void air_set_options(float temp_off, float humi_off, int standard)
{
    g_uoff_t = temp_off;
    g_uoff_h = humi_off;
    static const air_band_t *p25[] = {b_pm25_cn, b_pm25, b_pm25_eu}, *p10[] = {b_pm10_cn, b_pm10, b_pm10_eu};
    static const int n25[] = {N(b_pm25_cn), N(b_pm25), N(b_pm25_eu)}, n10[] = {N(b_pm10_cn), N(b_pm10), N(b_pm10_eu)};
    static const char *note[] = {"* Reference to China Standard GB 3095-2012", "* Reference to US EPA AQI",
                                 "* Reference to the European Air Quality Index (EEA)"};
    if (standard < 0 || standard > 2)
        standard = 1;
    infos[AIR_PM25].bands = p25[standard]; infos[AIR_PM25].nbands = n25[standard]; infos[AIR_PM25].note = note[standard];
    infos[AIR_PM10].bands = p10[standard]; infos[AIR_PM10].nbands = n10[standard]; infos[AIR_PM10].note = note[standard];
}

/* 5-minute means of the valid readings into table_<x>_data (stamped at the slot
 * start) + today's min/max into table_<x>_daily; data rows older than 32 days go. */
#define REC_SLOT 300
void air_record(const air_snapshot_t *o)
{
    static double sum[AIR_COUNT];
    static int cnt[AIR_COUNT];
    static time_t slot, pruned;
    if (!g_own || !g_sql)
        return;
    time_t now = o->stamp, cur = now - now % REC_SLOT;
    if (!slot)
        slot = cur;
    if (cur != slot) {
        sqlite3_exec(g_sql, "begin", NULL, NULL, NULL);
        struct tm tm;
        localtime_r(&slot, &tm);
        char date[16];
        strftime(date, sizeof date, "%Y-%m-%d", &tm);
        struct tm m0 = tm;
        m0.tm_hour = m0.tm_min = m0.tm_sec = 0;
        time_t mid = mktime(&m0);
        for (int i = 0; i < AIR_COUNT; i++) {
            if (!cnt[i])
                continue;
            double v = sum[i] / cnt[i];
            char q[400];
            snprintf(q, sizeof q, "insert or replace into table_%s_data(timeStamp,value) values(%lld,%.3f);"
                     "insert into table_%s_daily(date,timeStamp,maxValue,minValue) values('%s',%lld,%.3f,%.3f) "
                     "on conflict(date) do update set maxValue=max(maxValue,excluded.maxValue),"
                     "minValue=min(minValue,excluded.minValue);",
                     OWN_TABLES[i], (long long)slot, v, OWN_DAILY[i], date, (long long)mid, v, v);
            sqlite3_exec(g_sql, q, NULL, NULL, NULL);
            sum[i] = 0;
            cnt[i] = 0;
        }
        if (now - pruned > 86400) {
            for (int i = 0; i < AIR_COUNT; i++) {
                char q[160];
                snprintf(q, sizeof q, "delete from table_%s_data where timeStamp<%lld;", OWN_TABLES[i],
                         (long long)(now - 32 * 86400));
                sqlite3_exec(g_sql, q, NULL, NULL, NULL);
            }
            pruned = now;
        }
        sqlite3_exec(g_sql, "commit", NULL, NULL, NULL);
        slot = cur;
    }
    for (int i = 0; i < AIR_COUNT; i++)
        if (o->r[i].valid) {
            sum[i] += o->r[i].value;
            cnt[i]++;
        }
}

void air_set_reading(air_snapshot_t *o, air_sensor_t s, float v, int valid)
{
    if (s < 0 || s >= AIR_COUNT)
        return;
    o->r[s] = (air_reading_t){valid ? v : 0, valid};
    g_last[s] = o->r[s];
}

int air_replace_history(air_sensor_t s, const time_t *t, const float *v, int n)
{
    sqlite3 *db;
    if (!g_own || s < 0 || s >= AIR_COUNT)
        return -1;
    if (sqlite3_open_v2(g_db, &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        sqlite3_close(db);
        return -1;
    }
    sqlite3_busy_timeout(db, 3000);
    char q[400];
    snprintf(q, sizeof q, "begin; delete from table_%s_data; delete from table_%s_daily;", OWN_TABLES[s], OWN_DAILY[s]);
    int rc = sqlite3_exec(db, q, NULL, NULL, NULL), w = 0;
    for (int i = 0; rc == SQLITE_OK && i < n; i++) {
        struct tm tm;
        localtime_r(&t[i], &tm);
        char date[16];
        strftime(date, sizeof date, "%Y-%m-%d", &tm);
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        time_t mid = mktime(&tm);
        snprintf(q, sizeof q, "insert or replace into table_%s_data(timeStamp,value) values(%lld,%.3f);"
                 "insert into table_%s_daily(date,timeStamp,maxValue,minValue) values('%s',%lld,%.3f,%.3f) "
                 "on conflict(date) do update set maxValue=max(maxValue,excluded.maxValue),"
                 "minValue=min(minValue,excluded.minValue);",
                 OWN_TABLES[s], (long long)t[i], v[i], OWN_DAILY[s], date, (long long)mid, v[i], v[i]);
        rc = sqlite3_exec(db, q, NULL, NULL, NULL);
        w++;
    }
    sqlite3_exec(db, rc == SQLITE_OK ? "commit" : "rollback", NULL, NULL, NULL);
    sqlite3_close(db);
    return rc == SQLITE_OK ? w : -1;
}

/* Erase the recorded history (Settings > System > Reset). */
void air_clear_history(void)
{
    if (!g_own || !g_sql)
        return;
    for (int i = 0; i < AIR_COUNT; i++) {
        char q[160];
        snprintf(q, sizeof q, "delete from table_%s_data; delete from table_%s_daily;", OWN_TABLES[i], OWN_DAILY[i]);
        sqlite3_exec(g_sql, q, NULL, NULL, NULL);
    }
}

/* CO2 sensor calibration (direct i2c only; the stock kernel driver has no hook). */
int air_co2_asc(int on) { return use_si() ? si_scd40_asc(on) : -1; }
int air_co2_frc(int ppm, int *corr) { return use_si() ? si_scd40_frc(ppm, corr) : -1; }
