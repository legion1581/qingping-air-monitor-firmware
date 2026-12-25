/*
 * airdata — shared sensor / level / history layer for the Qingping Air
 * Monitor 2 UI experiments (used by both the LVGL and the Qt Quick app).
 *
 * Live values come from the stock kernel's sysfs files; history comes from
 * the stock app's SQLite database, opened read-only. Nothing here writes to
 * the device's storage.
 */
#ifndef AIRDATA_H
#define AIRDATA_H

#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Order = order of the stock card ring (main card first). */
typedef enum {
    AIR_TEMP = 0,
    AIR_HUMI,
    AIR_CO2,
    AIR_NOISE,
    AIR_PM25,
    AIR_PM10,
    AIR_TVOC,
    AIR_RING_COUNT,          /* the 7 sensors shown on the air page */
    AIR_PMV = AIR_RING_COUNT,
    AIR_PRESS,               /* air pressure, hPa: from Home Assistant (the extra tile), not a sensor of ours */
    AIR_OTEMP,               /* outdoor temperature, °C: from Home Assistant (Outdoor), not a sensor of ours */
    AIR_OHUMI,               /* outdoor humidity, %: from Home Assistant (Outdoor) */
    AIR_COUNT
} air_sensor_t;

typedef struct {
    float lo;                /* band starts at lo (inclusive) */
    const char *name;
    uint32_t color;          /* 0xRRGGBB */
} air_band_t;

typedef struct {
    const char *key;         /* "temp", "pm25", ... */
    const char *name;        /* "Temp", "PM2.5", ... */
    const char *title;       /* "About Temp & RH" uses this */
    const char *unit;        /* "°C", "µg/m³", ... */
    int decimals;
    const char *db_table;    /* table_<x>_data / table_<x>_daily */
    const char *db_daily;
    int nbands;
    const air_band_t *bands; /* for the About page; NULL for temp/humi/pmv */
    const char *note;        /* reference line under the bands */
} air_info_t;

typedef struct {
    float value;
    int valid;               /* 0 while the sensor is warming up */
} air_reading_t;

typedef struct {
    air_reading_t r[AIR_COUNT];
    int battery;             /* 0..100, -1 unknown */
    int charging;            /* external power present */
    int wifi;                /* 0 down, 1..4 bars */
    float lux;
    time_t stamp;
} air_snapshot_t;

const air_info_t *air_info(air_sensor_t s);

/* A reading that comes from outside (AIR_PRESS, AIR_OTEMP, AIR_OHUMI): into the snapshot and the live value. */
void air_set_reading(air_snapshot_t *o, air_sensor_t s, float v, int valid);
/* Replace a sensor's recorded history with 5-minute values (t = slot start, oldest first).
 * Opens its own database connection, so it may run in a forked child. Returns rows written, -1 on error. */
int air_replace_history(air_sensor_t s, const time_t *t, const float *v, int n);

/* Level of a value: index into the sensor's band table (or the built-in
 * temp/humi/pmv scales), its text ("Slightly low") and colour. */
int         air_level(air_sensor_t s, float v);
const char *air_level_text(air_sensor_t s, float v);
uint32_t    air_level_color(air_sensor_t s, float v);
/* Formats with the sensor's decimals; "--" when invalid. */
void        air_format(air_sensor_t s, const air_reading_t *r, char *buf, int len);

/* Opens sysfs paths / DB. Call once. Env overrides:
 *   AIR_SYSROOT   prefix for sysfs/data paths (testing on a PC copy)
 *   AIR_DB        path of Snow2.db
 *   AIR_TEMP_OFFSET  fixed temperature compensation in °C */
int  air_init(void);
/* Reads every sensor (fast, ~10 ms). Safe to call every 1-2 s. */
void air_poll(air_snapshot_t *out);
void air_poll_power(air_snapshot_t *out);   /* battery + charger only */
/* Display brightness 0..100 (runtime only, not persistent). */
int  air_get_brightness(void);
void air_set_brightness(int pct);
int  air_get_backlight(void);           /* raw backlight 0..1000 */
void air_set_backlight(int v);
float air_read_lux(void);               /* light sensor only, lux; -1 if unreadable */
void air_shutdown(void);

/* History. Returns number of points written (<= max).
 * hourly: last 24 h, one point per hour (mean of the 15-min samples),
 *         oldest first; missing hours have valid=0.
 * daily:  last 30 days, min/max per day, oldest first. */
typedef struct {
    time_t t;
    float v;          /* hourly mean or daily max */
    float vmin;       /* daily min (hourly: same as v) */
    int valid;
} air_point_t;

int air_history_hourly(air_sensor_t s, air_point_t *out, int max);
int air_history_daily(air_sensor_t s, air_point_t *out, int max);
/* Range [lo, hi] a chart of these points should map onto its bar track. */
void air_history_range(air_sensor_t s, const air_point_t *p, int n, int daily, float *lo, float *hi);

/* User options: temperature (°C) and humidity (%RH) offsets added to the readings,
 * PM grading standard 0 = China, 1 = US EPA, 2 = EU (EEA). */
void air_set_options(float temp_off, float humi_off, int standard);
/* Call after every air_poll(): 5-min means into our own history DB (no-op on stock). */
void air_record(const air_snapshot_t *o);
void air_clear_history(void);
/* SCD40: automatic self-calibration on/off (RAM, re-apply after start); forced
 * recalibration to ppm (sensor in that air for 3+ min), *corr = applied correction. */
int air_co2_asc(int on);
int air_co2_frc(int ppm, int *corr);

/* Short explanatory paragraph for the About page. */
const char *air_about(air_sensor_t s);

#ifdef __cplusplus
}
#endif
#endif
