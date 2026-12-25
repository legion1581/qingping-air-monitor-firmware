/*
 * CGS2 sensors over i2c-dev (no kernel drivers needed). Buses and addresses as
 * on the stock board: i2c-1 = SHT4x 0x44, OPT3004 0x45, SGP40 0x59, SCD40 0x62;
 * i2c-3 (24 kHz) = PM module 0x12, enabled by GPIO2_A5 (gpiochip2 line 5).
 * The TCBP001MB pressure sensor in the stock DT is not fitted.
 */
#define _GNU_SOURCE
#include "sensors_i2c.h"
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static int b1 = -1, b3 = -1, pm_line = -1;

static void msleep(int ms) { struct timespec t = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&t, NULL); }

static int xfer(int bus, uint8_t addr, const uint8_t *w, int wn, uint8_t *r, int rn)
{
    struct i2c_msg m[2];
    int n = 0;
    if (wn) m[n++] = (struct i2c_msg){addr, 0, (uint16_t)wn, (uint8_t *)w};
    if (rn) m[n++] = (struct i2c_msg){addr, I2C_M_RD, (uint16_t)rn, r};
    struct i2c_rdwr_ioctl_data d = {m, (uint32_t)n};
    return ioctl(bus, I2C_RDWR, &d) == n ? 0 : -1;
}
static int wr16(int bus, uint8_t a, uint16_t cmd)
{
    uint8_t c[2] = {cmd >> 8, cmd & 0xff};
    return xfer(bus, a, c, 2, NULL, 0);
}

/* Sensirion CRC-8 (poly 0x31, init 0xff) */
static uint8_t scrc(const uint8_t *p)
{
    uint8_t c = 0xff;
    for (int i = 0; i < 2; i++) {
        c ^= p[i];
        for (int b = 0; b < 8; b++) c = c & 0x80 ? (uint8_t)((c << 1) ^ 0x31) : (uint8_t)(c << 1);
    }
    return c;
}
/* n words with CRC from the bus into w[] */
static int swords(const uint8_t *r, int n, uint16_t *w)
{
    for (int i = 0; i < n; i++) {
        if (scrc(r + 3 * i) != r[3 * i + 2]) return -1;
        w[i] = (uint16_t)(r[3 * i] << 8 | r[3 * i + 1]);
    }
    return 0;
}

static int pm_enable(int on)
{
    if (pm_line < 0) {
        int chip = open("/dev/gpiochip2", O_RDWR | O_CLOEXEC);
        if (chip < 0) return -1;
        struct gpio_v2_line_request req;
        memset(&req, 0, sizeof(req));
        req.offsets[0] = 5;                     /* GPIO2_A5 */
        req.num_lines = 1;
        req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
        req.config.num_attrs = 1;
        req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
        req.config.attrs[0].attr.values = (uint64_t)!!on;
        req.config.attrs[0].mask = 1;
        snprintf(req.consumer, sizeof(req.consumer), "pm-enable");
        int rc = ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req);
        close(chip);
        if (rc < 0) return -1;
        pm_line = req.fd;
        return 0;
    }
    struct gpio_v2_line_values v = {(uint64_t)!!on, 1};
    return ioctl(pm_line, GPIO_V2_LINE_SET_VALUES_IOCTL, &v);
}

int si_open(void)
{
    if (b1 < 0) b1 = open("/dev/i2c-1", O_RDWR | O_CLOEXEC);
    if (b3 < 0) b3 = open("/dev/i2c-3", O_RDWR | O_CLOEXEC);
    if (b1 < 0) return -1;
    /* SCD40: may still be measuring (stock, or a previous run): stop, then start */
    wr16(b1, 0x62, 0x3f86);                     /* stop_periodic_measurement */
    msleep(500);
    wr16(b1, 0x62, 0x21b1);                     /* start_periodic_measurement */
    /* OPT3004: auto range, 800 ms, continuous */
    uint8_t cfg[3] = {0x01, 0xce, 0x10};
    xfer(b1, 0x45, cfg, 3, NULL, 0);
    if (b3 >= 0) pm_enable(1);
    return 0;
}

void si_close(void)
{
    if (b1 >= 0) {
        wr16(b1, 0x62, 0x3f86);                 /* SCD40 stop */
        wr16(b1, 0x59, 0x3615);                 /* SGP40 heater off */
        close(b1); b1 = -1;
    }
    if (pm_line >= 0) { pm_enable(0); close(pm_line); pm_line = -1; }
    if (b3 >= 0) { close(b3); b3 = -1; }
}

int si_sht4x(float *t, float *rh)
{
    uint8_t c = 0xfd, r[6];
    uint16_t w[2];
    if (b1 < 0 || xfer(b1, 0x44, &c, 1, NULL, 0)) return -1;
    msleep(10);                                 /* high precision: 8.3 ms */
    if (xfer(b1, 0x44, NULL, 0, r, 6) || swords(r, 2, w)) return -1;
    *t = -45.0f + 175.0f * w[0] / 65535.0f;
    float h = -6.0f + 125.0f * w[1] / 65535.0f;
    *rh = h < 0 ? 0 : h > 100 ? 100 : h;
    return 0;
}

int si_scd40(int *co2, float *t, float *rh)
{
    uint8_t r[9];
    uint16_t w[3];
    if (b1 < 0 || wr16(b1, 0x62, 0xe4b8)) return -1;        /* get_data_ready_status */
    msleep(1);
    if (xfer(b1, 0x62, NULL, 0, r, 3) || swords(r, 1, w) || !(w[0] & 0x7ff)) return -1;
    if (wr16(b1, 0x62, 0xec05)) return -1;                  /* read_measurement */
    msleep(1);
    if (xfer(b1, 0x62, NULL, 0, r, 9) || swords(r, 3, w)) return -1;
    *co2 = w[0];
    if (t) *t = -45.0f + 175.0f * w[1] / 65535.0f;
    if (rh) *rh = 100.0f * w[2] / 65535.0f;
    return 0;
}

/* one command word + one argument word (with CRC) */
static int wr16a(int bus, uint8_t a, uint16_t cmd, uint16_t arg)
{
    uint8_t c[5] = {cmd >> 8, cmd & 0xff, arg >> 8, arg & 0xff, 0};
    c[4] = scrc(c + 2);
    return xfer(bus, a, c, 5, NULL, 0);
}

int si_scd40_asc(int on)
{
    if (b1 < 0) return -1;
    wr16(b1, 0x62, 0x3f86);                     /* stop_periodic_measurement */
    msleep(500);
    int rc = wr16a(b1, 0x62, 0x2416, on ? 1 : 0); /* set_automatic_self_calibration_enabled */
    msleep(2);
    wr16(b1, 0x62, 0x21b1);                     /* start_periodic_measurement */
    return rc;
}

int si_scd40_frc(int ppm, int *corr)
{
    uint8_t r[3];
    uint16_t w;
    if (b1 < 0) return -1;
    wr16(b1, 0x62, 0x3f86);
    msleep(500);
    int rc = wr16a(b1, 0x62, 0x362f, (uint16_t)ppm); /* perform_forced_recalibration */
    msleep(420);
    if (!rc && !xfer(b1, 0x62, NULL, 0, r, 3) && !swords(r, 1, &w) && w != 0xffff) {
        if (corr) *corr = (int)w - 0x8000;
    } else
        rc = -1;
    wr16(b1, 0x62, 0x21b1);
    return rc;
}

int si_sgp40_raw(float t, float rh, int *sraw)
{
    uint16_t hw = (uint16_t)(rh * 65535.0f / 100.0f), tw = (uint16_t)((t + 45.0f) * 65535.0f / 175.0f);
    uint8_t c[8] = {0x26, 0x0f, hw >> 8, hw & 0xff, 0, tw >> 8, tw & 0xff, 0}, r[3];
    uint16_t w;
    c[4] = scrc(c + 2);
    c[7] = scrc(c + 5);
    if (b1 < 0 || xfer(b1, 0x59, c, 8, NULL, 0)) return -1;
    msleep(30);
    if (xfer(b1, 0x59, NULL, 0, r, 3) || swords(r, 1, &w)) return -1;
    *sraw = w;
    return 0;
}

int si_opt3004(float *lux)
{
    uint8_t reg = 0, r[2];
    if (b1 < 0 || xfer(b1, 0x45, &reg, 1, r, 2)) return -1;
    uint16_t v = (uint16_t)(r[0] << 8 | r[1]);
    *lux = 0.01f * (float)(1u << (v >> 12)) * (float)(v & 0xfff);
    return 0;
}

/* Plantower-style frame over plain I2C reads: "BM", len 28, 13 words,
 * checksum = sum of the first 30 bytes. Words 4..6 = PM1/2.5/10 (atmospheric);
 * bytes 18..21 = serial. The module sometimes returns a half-updated frame
 * (tail 0xff): the checksum catches it, retry. */
int si_pm(int *pm1, int *pm25, int *pm10, char sn[9])
{
    uint8_t f[32];
    if (b3 < 0) return -1;
    for (int tries = 0; tries < 4; tries++, msleep(150)) {
        if (xfer(b3, 0x12, NULL, 0, f, 32) || f[0] != 0x42 || f[1] != 0x4d || f[3] != 28) continue;
        unsigned s = 0;
        for (int i = 0; i < 30; i++) s += f[i];
        if (s != (unsigned)(f[30] << 8 | f[31])) continue;
        *pm1 = f[10] << 8 | f[11];
        *pm25 = f[12] << 8 | f[13];
        *pm10 = f[14] << 8 | f[15];
        if (sn) snprintf(sn, 9, "%02X%02X%02X%02X", f[18], f[19], f[20], f[21]);
        return 0;
    }
    return -1;
}
