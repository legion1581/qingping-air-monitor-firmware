#define _GNU_SOURCE
/*
 * airsvc — tiny HTTP/JSON front for common/airdata, used by the Cog (WPE WebKit) UI.
 *
 *   airsvc <webroot> [port]        listens on 127.0.0.1 only (default 8090)
 *
 *   GET /api/meta                  static sensor info (names, units, bands, about text)
 *   GET /api/now                   latest snapshot (polled every 2 s)
 *   GET /api/wait?ev=N             held open until something the UI must show at once happens
 *                                  (charger plugged/unplugged, top button), at most 25 s; {"ev":M}
 *   GET /api/history?s=N&d=0|1     24 h hourly or 30 day min/max history
 *   GET /api/brightness?v=N        set backlight (runtime only, turns auto off), returns current value
 *   GET /api/brightness?auto=1|0   automatic backlight from the OPT3004 light sensor (default on)
 *   GET /api/wifi/...              Wi-Fi settings (see wifi.inc.c)
 *   GET /api/custom/...            your own interface and back end (see custom.inc.c)
 *   GET /anything-else             static file from <webroot> (the interface folder run-air.sh
 *                                  chose: built-in /opt/qpam/web or yours)
 *
 * The rest of the API is listed in each part: settings.inc.c (settings, Bluetooth, system),
 * wifi.inc.c, ha.inc.c, mqtt.inc.c, weather.inc.c, phone.inc.c, ota.inc.c, about.inc.c and
 * custom.inc.c. Built static: one file that needs nothing from the system's libraries.
 * Data lives on /data (/data/qpam: settings, history, Home Assistant sign-in).
 */
#include "airdata.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/netlink.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <ctype.h>

static const char *root;
static air_snapshot_t snap;

/* Auto-brightness, as stock (ScreenAPI, reversed 2026-12-22): the light sensor is read every
 * 1 s into a 10-sample moving average, mapped piecewise to the backlight (0..1000):
 *   < 4 lx -> 20, 4..50 -> 21..300, 51..300 -> 301..600, 301..900 -> 601..900,
 *   901..1500 -> 901..1000, brighter -> 1000;
 * a target within 10 of the backlight is ignored, else it fades there by 3 every 30 ms. */
static int g_auto = 1;
static int g_screen_off;      /* night clock / HA: backlight off until a touch */
static int g_locked;          /* top button: screen off and touches ignored until the next press */
/* UI <-> MQTT: the screen saver state the UI reports, commands and messages from HA */
static int g_saver_on, g_cmd_saver = -1, g_cmd_id, g_msg_id;
static char g_msg[256];
static float g_luxq[10];
static int g_luxn, g_luxi;
static int g_bl_goal = -1;          /* fading towards this backlight, -1 idle */

static int lux_to_bl(int l)
{
    static const int seg[][4] = {{4, 21, 50, 300}, {51, 301, 300, 600}, {301, 601, 900, 900},
                                 {901, 901, 1500, 1000}};
    if (l < 4)
        return 20;
    for (unsigned i = 0; i < sizeof seg / sizeof seg[0]; i++)
        if (l <= seg[i][2])
            return (int)(seg[i][1] + (float)(seg[i][3] - seg[i][1]) / (seg[i][2] - seg[i][0]) *
                                         (l - seg[i][0]));
    return 1000;
}

static int lux_avg(void)
{
    double s = 0;
    for (int i = 0; i < g_luxn; i++)
        s += g_luxq[i];
    return g_luxn ? (int)(s / g_luxn) : -1;
}

/* now: straight to the target (the screen comes back on) */
static void auto_brightness(void)
{
    g_bl_goal = -1;
    if (g_auto && !g_screen_off && g_luxn)
        air_set_backlight(lux_to_bl(lux_avg()));
}

/* every 1 s */
static void light_tick(void)
{
    float l = air_read_lux();
    if (l >= 0) {
        g_luxq[g_luxi] = l;
        g_luxi = (g_luxi + 1) % 10;
        if (g_luxn < 10)
            g_luxn++;
    }
    if (!g_auto || g_screen_off || !g_luxn) {
        g_bl_goal = -1;
        return;
    }
    int t = lux_to_bl(lux_avg()), cur = air_get_backlight();
    g_bl_goal = cur >= 0 && abs(t - cur) >= 10 ? t : -1;
}

/* every 30 ms while fading; 1 while still fading */
static int fade_tick(void)
{
    if (g_bl_goal < 0 || !g_auto || g_screen_off) {
        g_bl_goal = -1;
        return 0;
    }
    int cur = air_get_backlight();
    if (cur < 0) {
        g_bl_goal = -1;
        return 0;
    }
    int v = cur + (g_bl_goal > cur ? 3 : -3);
    if (abs(v - g_bl_goal) < 3) {
        v = g_bl_goal;
        g_bl_goal = -1;
    }
    air_set_backlight(v);
    return g_bl_goal >= 0;
}
static int rev;
static volatile sig_atomic_t quit;
/* settings.inc.c (unit conversion for what the UI shows) */
static float cv(int s, float v);
static void cv_format(int s, float v, int valid, char *out, int len);
static const char *cv_unit(int s, const char *u);
static const char *cv_name(int s, const char *n);
static int x_unit_dp(const char *u);
static char g_xunit[16];
static int g_home;   /* bumped by the top button (qpam-homekey): the UI goes back to the air page */
static void settings_brightness(int pct, int autob);

/* ---- growable output buffer with JSON helpers ---- */
typedef struct { char *p; size_t n, cap; } buf_t;

static void bput(buf_t *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void bprintf(buf_t *b, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    bput(b, tmp, n < (int)sizeof tmp ? (size_t)n : sizeof tmp - 1);
}

static void bstr(buf_t *b, const char *s)
{
    bput(b, "\"", 1);
    for (; s && *s; s++) {
        unsigned char c = *s;
        if (c == '"' || c == '\\') { char e[2] = { '\\', c }; bput(b, e, 2); }
        else if (c == '\n') bput(b, "\\n", 2);
        else if (c < 0x20) bprintf(b, "\\u%04x", c);
        else bput(b, (const char *)&c, 1);
    }
    bput(b, "\"", 1);
}

static void bcolor(buf_t *b, uint32_t c) { bprintf(b, "\"#%06x\"", c & 0xffffff); }

/* ---- API ---- */
static void api_meta(buf_t *b)
{
    bput(b, "{\"sensors\":[", 12);
    for (int s = 0; s < AIR_COUNT; s++) {
        const air_info_t *in = air_info((air_sensor_t)s);
        if (s) bput(b, ",", 1);
        bput(b, "{\"key\":", 7); bstr(b, in->key);
        bput(b, ",\"name\":", 8); bstr(b, cv_name(s, in->name));
        bput(b, ",\"title\":", 9); bstr(b, cv_name(s, in->title));
        bput(b, ",\"unit\":", 8); bstr(b, cv_unit(s, in->unit));
        bput(b, ",\"note\":", 8); bstr(b, in->note ? in->note : "");
        bput(b, ",\"about\":", 9); bstr(b, air_about((air_sensor_t)s));
        bput(b, ",\"bands\":[", 10);
        for (int i = 0; i < in->nbands; i++) {
            char range[48];
            float lo = cv(s, in->bands[i].lo), hi = i + 1 < in->nbands ? cv(s, in->bands[i + 1].lo) : 0;
            if (s == AIR_PRESS) {           /* in the HA sensor's unit, at its usual precision */
                int dp = x_unit_dp(g_xunit);
                if (dp < 0) dp = 0;
                if (i + 1 < in->nbands) snprintf(range, sizeof range, "%.*f ~ %.*f", dp, lo, dp, hi);
                else snprintf(range, sizeof range, "%.*f+", dp, lo);
            } else if (i + 1 < in->nbands)
                snprintf(range, sizeof range, "%g ~ %g", roundf(lo * 10) / 10, roundf(hi * 10) / 10);
            else
                snprintf(range, sizeof range, "%g+", roundf(lo * 10) / 10);
            bprintf(b, "%s{\"name\":", i ? "," : ""); bstr(b, in->bands[i].name);
            bput(b, ",\"color\":", 9); bcolor(b, in->bands[i].color);
            bput(b, ",\"range\":", 9); bstr(b, range);
            bput(b, "}", 1);
        }
        bput(b, "]}", 2);
    }
    bput(b, "]}", 2);
}

static void ha_out_json(buf_t *b);
static void ota_now_json(buf_t *b);
static void phone_now_json(buf_t *b);
static int bt_state(void);
static void jesc(char *out, size_t len, const char *s);
static void api_now(buf_t *b)
{
    time_t tnow = time(NULL);
    struct tm ltm;
    localtime_r(&tnow, &ltm);
    bprintf(b, "{\"rev\":%d,\"battery\":%d,\"charging\":%d,\"wifi\":%d,\"brightness\":%d,"
            "\"auto\":%d,\"lux\":%.1f,\"tzoff\":%ld,\"home\":%d,\"bt\":%d",
            rev, snap.battery, snap.charging, snap.wifi, air_get_brightness(), g_auto, snap.lux,
            (long)ltm.tm_gmtoff, g_home, bt_state());
    /* noise: re-read on every request (qpam-noise writes every 0.5 s) so a sound
     * shows within ~1 s instead of waiting for the 2 s sensor poll */
    {
        char nb[16];
        int fd = open("/run/qpam/noise_level", O_RDONLY);
        if (fd >= 0) {
            ssize_t k = read(fd, nb, sizeof nb - 1);
            close(fd);
            if (k > 0) {
                nb[k] = 0;
                float v = strtof(nb, NULL);
                if (v > 0) { snap.r[AIR_NOISE].value = v; snap.r[AIR_NOISE].valid = 1; }
            }
        }
    }
    bprintf(b, ",\"screen_off\":%d,\"locked\":%d,\"cmd\":{\"id\":%d,\"saver\":%d},\"msg\":{\"id\":%d,\"text\":",
            g_screen_off, g_locked, g_cmd_id, g_cmd_saver, g_msg_id);
    bstr(b, g_msg);
    bput(b, "}", 1);
    ha_out_json(b);
    ota_now_json(b);
    phone_now_json(b);
    bput(b, ",\"s\":[", 6);
    for (int s = 0; s < AIR_COUNT; s++) {
        const air_reading_t *r = &snap.r[s];
        char t[24];
        cv_format(s, r->value, r->valid, t, sizeof t);
        if (s) bput(b, ",", 1);
        bput(b, "{\"t\":", 5); bstr(b, t);
        bprintf(b, ",\"v\":%.3f,\"ok\":%d,\"lv\":", cv(s, r->value), r->valid);
        bstr(b, r->valid ? air_level_text((air_sensor_t)s, r->value) : "Preparing");
        bput(b, ",\"c\":", 5);
        bcolor(b, r->valid ? air_level_color((air_sensor_t)s, r->value) : 0x808080);
        bput(b, "}", 1);
    }
    bput(b, "]}", 2);
}

static void api_history(buf_t *b, int s, int daily)
{
    air_point_t p[30];
    if (s < 0 || s >= AIR_COUNT) s = AIR_PM25;
    int n = daily ? air_history_daily((air_sensor_t)s, p, 30) : air_history_hourly((air_sensor_t)s, p, 24);
    float lo, hi;
    air_history_range((air_sensor_t)s, p, n, daily, &lo, &hi);
    bprintf(b, "{\"lo\":%.3f,\"hi\":%.3f,\"points\":[", cv(s, lo), cv(s, hi));
    for (int i = 0; i < n; i++) {
        struct tm tm;
        localtime_r(&p[i].t, &tm);
        char lab[16] = "", when[24], vt[24], mt[24];
        if (!daily && tm.tm_hour % 2 == 0)
            snprintf(lab, sizeof lab, "%d:00", tm.tm_hour);
        if (daily && (n - 1 - i) % 7 == 0)
            snprintf(lab, sizeof lab, "%d/%d", tm.tm_mon + 1, tm.tm_mday);
        strftime(when, sizeof when, daily ? "%b %d" : "%H:00", &tm);
        cv_format(s, p[i].v, 1, vt, sizeof vt);
        cv_format(s, p[i].vmin, 1, mt, sizeof mt);
        if (i) bput(b, ",", 1);
        bput(b, "{\"label\":", 9); bstr(b, lab);
        bput(b, ",\"when\":", 8); bstr(b, when);
        bprintf(b, ",\"v\":%.3f,\"vmin\":%.3f,\"ok\":%d,\"vt\":", cv(s, p[i].v), cv(s, daily ? p[i].vmin : lo), p[i].valid);
        bstr(b, vt);
        bput(b, ",\"mt\":", 6); bstr(b, mt);
        bput(b, ",\"c\":", 5); bcolor(b, air_level_color((air_sensor_t)s, p[i].v));
        bput(b, "}", 1);
    }
    bput(b, "]}", 2);
}

/* ---- HTTP ---- */
static void send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;
        p += w;
        n -= w;
    }
}

static void respond(int fd, int code, const char *type, const char *body, size_t len)
{
    char h[256];
    int n = snprintf(h, sizeof h,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     code, code == 200 ? "OK" : "Not Found", type, len);
    send_all(fd, h, n);
    send_all(fd, body, len);
}

static const char *mime(const char *path)
{
    const char *e = strrchr(path, '.');
    if (!e) return "application/octet-stream";
    if (!strcmp(e, ".html")) return "text/html; charset=utf-8";
    if (!strcmp(e, ".js")) return "text/javascript; charset=utf-8";
    if (!strcmp(e, ".css")) return "text/css; charset=utf-8";
    if (!strcmp(e, ".ttf")) return "font/ttf";
    if (!strcmp(e, ".otf")) return "font/otf";
    if (!strcmp(e, ".woff2")) return "font/woff2";
    if (!strcmp(e, ".png")) return "image/png";
    if (!strcmp(e, ".svg")) return "image/svg+xml";
    return "application/octet-stream";
}

static void serve_file(int fd, const char *url)
{
    char path[1600];
    if (strstr(url, "..")) { respond(fd, 404, "text/plain", "no", 2); return; }
    snprintf(path, sizeof path, "%s%s", root, strcmp(url, "/") ? url : "/index.html");
    int f = open(path, O_RDONLY);
    struct stat st;
    if (f < 0 || fstat(f, &st) < 0 || !S_ISREG(st.st_mode)) {
        if (f >= 0) close(f);
        respond(fd, 404, "text/plain", "not found", 9);
        return;
    }
    char *data = malloc(st.st_size + 1);
    ssize_t got = 0;
    while (got < st.st_size) {
        ssize_t r = read(f, data + got, st.st_size - got);
        if (r <= 0) break;
        got += r;
    }
    close(f);
    respond(fd, 200, mime(path), data, got);
    free(data);
}

#include "wifi.inc.c"
#include "about.inc.c"

static int qint(const char *q, const char *key, int def)
{
    char k[16];
    snprintf(k, sizeof k, "%s=", key);
    for (const char *p = q; p && (p = strstr(p, k)); p++)
        if (p == q || p[-1] == '?' || p[-1] == '&')
            return atoi(p + strlen(k));
    return def;
}

#include "settings.inc.c"
#include "ha.inc.c"
static void settings_brightness(int pct, int autob)
{
    char v[16];
    if (pct >= 0) { snprintf(v, sizeof v, "%d", pct); snprintf(sfind("brightness")->val, 160, "%s", v); }
    if (autob >= 0) snprintf(sfind("auto_bright")->val, 160, "%d", autob);
    settings_save();
}
static int settings_saved_brightness(void) { return atoi(sfind("brightness")->val); }
static void write_bl0(void) { int fd = open("/sys/class/backlight/backlight/brightness", O_WRONLY);
    if (fd >= 0) { if (write(fd, "0", 1) < 0) {} close(fd); } }
#include "mqtt.inc.c"
#include "homekit.inc.c"
#include "ota.inc.c"
#include "weather.inc.c"
#include "phone.inc.c"
#include "custom.inc.c"

static int wait_park(int fd, const char *q);
static void ev_bump(void);
static int handle(int fd)
{
    char req[4096];
    size_t n = 0;
    struct timeval tv = { 2, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    while (n < sizeof req - 1) {
        ssize_t r = read(fd, req + n, sizeof req - 1 - n);
        if (r <= 0) break;
        n += r;
        req[n] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    req[n] = 0;
    char method[8], url[1024];
    if (sscanf(req, "%7s %1023s", method, url) != 2) return 0;

    char *q = strchr(url, '?');
    if (q) *q++ = 0;
    buf_t b = { 0 };
    if (!strcmp(url, "/api/wait")) return wait_park(fd, q);
    if (!strcmp(url, "/api/meta")) api_meta(&b);
    else if (!strcmp(url, "/api/now")) api_now(&b);
    else if (!strcmp(url, "/api/about")) api_about(&b);
    else if (!strcmp(url, "/api/ui/home")) {
        /* top button = lock key: a press with the screen on locks it (backlight off, the UI
         * ignores touches); a press with the screen off (locked, night clock, or switched off
         * from Home Assistant) turns it on and goes back to the air page */
        if (g_screen_off) { screen_set(1); g_home++; }
        else { screen_set(0); g_locked = 1; }
        rev++; mqtt_dirty(); ev_bump();
        bprintf(&b, "{\"home\":%d,\"locked\":%d}", g_home, g_locked);
    }
    else if (!strcmp(url, "/api/history")) api_history(&b, qint(q, "s", AIR_PM25), qint(q, "d", 0));
    else if (!strcmp(url, "/api/ui/saver")) { g_saver_on = qint(q, "on", 0); mqtt_dirty(); bprintf(&b, "{\"ok\":true}"); }
    else if (ha_route(url, q, &b) || ota_route(url, q, &b) || wx_route(url, q, &b) || phone_route(url, q, &b)) {}
    else if (!strcmp(url, "/api/ssh/status")) {
        char out[512] = "";
        const char *a[] = {"/usr/local/sbin/qpam-ssh", "status", NULL};
        capture(a, out, sizeof out);
        char *e = strrchr(out, '}');
        if (!e) bprintf(&b, "{\"keys\":0");
        else { *e = 0; bput(&b, out, strlen(out)); }
        bprintf(&b, ",\"on\":%d}", sint("ssh"));
    } else if (!strcmp(url, "/api/ssh/github") || !strcmp(url, "/api/ssh/clear")) {
        char user[64] = "";
        qstr(q, "user", user, sizeof user);
        const char *a[] = {"/usr/local/sbin/qpam-ssh", url[9] == 'g' ? "github" : "clear", user, NULL};
        spawn(a);
        bprintf(&b, "{\"ok\":true}");
    }
    else if (!strncmp(url, "/api/wifi/", 10)) {
        if (!wifi_route(url, q, &b)) { free(b.p); respond(fd, 404, "text/plain", "not found", 9); return 0; }
    } else if (!strcmp(url, "/api/screen")) {
        /* off=1: backlight to 0 (screen saver "screen off"); off=0: back to the saved level */
        int off = qint(q, "off", -1);
        /* the UI (screen saver following the room light) never unlocks: only the button or HA */
        if (off == 1 || (off == 0 && !g_locked)) { screen_set(!off); mqtt_dirty(); }
        bprintf(&b, "{\"off\":%d}", g_screen_off);
    } else if (!strcmp(url, "/api/brightness")) {
        int v = qint(q, "v", -1), au = qint(q, "auto", -1);
        if (v >= 0) {
            g_auto = 0;
            air_set_brightness(v < 5 ? 5 : v > 100 ? 100 : v);
            settings_brightness(air_get_brightness(), 0);
        }
        if (au >= 0) {
            g_auto = !!au;      /* the next light tick fades to the target */
            settings_brightness(-1, g_auto);
        }
        mqtt_dirty();
        bprintf(&b, "{\"brightness\":%d,\"auto\":%d}", air_get_brightness(), g_auto);
    } else if (!custom_route(url, q, &b) && !homekit_route(url, &b) && !settings_route(url, q, &b)) {
        serve_file(fd, url);
        return 0;
    }
    respond(fd, 200, "application/json", b.p, b.n);
    free(b.p);
    return 0;
}

static void on_signal(int s) { (void)s; quit = 1; }

/* ---- instant events: the UI polls /api/now once a second; things the user does by hand
 * (plugging the charger, the top button) should show at once, so the UI also keeps one
 * /api/wait request open, answered as soon as g_ev changes. */
static int g_ev = 1;
static struct { int fd, ev; time_t until; } g_wait[6];

static void wait_answer(int i)
{
    char j[32];
    int n = snprintf(j, sizeof j, "{\"ev\":%d}", g_ev);
    respond(g_wait[i].fd, 200, "application/json", j, n);
    close(g_wait[i].fd);
    g_wait[i].fd = 0;
}
static void wait_flush(int all)
{
    time_t t = time(NULL);
    for (int i = 0; i < 6; i++)
        if (g_wait[i].fd && (all || g_wait[i].ev != g_ev || t >= g_wait[i].until)) wait_answer(i);
}
static void ev_bump(void) { g_ev++; wait_flush(0); }
/* returns 1 when fd was parked (the caller must not close it) */
static int wait_park(int fd, const char *q)
{
    int ev = qint(q, "ev", -1);
    for (int i = 0; ev == g_ev && i < 6; i++)
        if (!g_wait[i].fd) { g_wait[i].fd = fd; g_wait[i].ev = ev; g_wait[i].until = time(NULL) + 25; return 1; }
    char j[32];
    int n = snprintf(j, sizeof j, "{\"ev\":%d}", g_ev);
    respond(fd, 200, "application/json", j, n);
    return 0;
}

/* kernel uevents: the PMIC raises an IRQ on plug-in/out and the charger driver sends a
 * power_supply change at once; re-read the charger then instead of on the next 2 s poll */
static int uevent_open(void)
{
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    struct sockaddr_nl nl = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    if (fd >= 0 && bind(fd, (struct sockaddr *)&nl, sizeof nl) < 0) { close(fd); fd = -1; }
    if (fd < 0) perror("airsvc: uevent socket");
    return fd;
}
static void uevent_io(int fd)
{
    char m[2048];
    int power = 0, bt = 0;
    ssize_t n;
    while ((n = recv(fd, m, sizeof m - 1, 0)) > 0) {
        m[n] = 0;
        for (char *s = m; s < m + n; s += strlen(s) + 1)
            if (!strcmp(s, "SUBSYSTEM=power_supply")) power = 1;
            else if (!strcmp(s, "SUBSYSTEM=bluetooth")) bt = 1;   /* a link came up or went */
    }
    if (bt) ev_bump();
    if (!power) return;
    int was = snap.charging, bat = snap.battery;
    air_poll_power(&snap);
    if (snap.charging != was || snap.battery != bat) { rev++; mqtt_dirty(); ev_bump(); }
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <webroot> [port]\n", argv[0]);
        return 2;
    }
    root = argv[1];
    int port = argc > 2 ? atoi(argv[2]) : 8090;

    struct sigaction sa = { 0 };
    sa.sa_handler = on_signal; /* no SA_RESTART: select() returns EINTR */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);   /* reap qpam-bootctl / systemctl children */

    int ls = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) < 0 || listen(ls, 16) < 0) {
        perror("airsvc: bind");
        return 1;
    }

    air_init();
    settings_boot();
    phone_boot();
    air_poll(&snap);
    rev = 1;
    int uev = uevent_open();
    struct timespec next, next_lux, next_fade;
    clock_gettime(CLOCK_MONOTONIC, &next);
    next_lux = next_fade = next;
    int fading = 0;
    fprintf(stderr, "airsvc: serving %s on 127.0.0.1:%d\n", root, port);

    while (!quit) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
#define MS_TO(t) (((t).tv_sec - now.tv_sec) * 1000 + ((t).tv_nsec - now.tv_nsec) / 1000000)
        if (MS_TO(next_lux) <= 0) {             /* auto-brightness: light every 1 s */
            light_tick();
            next_lux = now;
            next_lux.tv_sec += 1;
            if (g_bl_goal >= 0 && !fading) {
                fading = 1;
                next_fade = now;
            }
        }
        if (fading && MS_TO(next_fade) <= 0) {  /* fade: 3 steps every 30 ms */
            fading = fade_tick();
            next_fade = now;
            next_fade.tv_nsec += 30000000;
            if (next_fade.tv_nsec >= 1000000000) {
                next_fade.tv_sec++;
                next_fade.tv_nsec -= 1000000000;
            }
        }
        long ms = MS_TO(next);
        if (ms <= 0) {
            air_poll(&snap);
            ha_readings(&snap);
            air_record(&snap);
            ha_tick(0);
            wx_tick();
            ota_tick();
            rev++;
            next = now;
            next.tv_sec += 2;
            ms = 2000;
        }
        mqtt_tick();
        phone_tick();
        wait_flush(0);   /* 25 s timeouts */
        fd_set rf, wf;
        FD_ZERO(&rf);
        FD_ZERO(&wf);
        FD_SET(ls, &rf);
        if (uev >= 0) FD_SET(uev, &rf);
        int mfd = mqtt_fds(&rf, &wf), pfd = phone_fds(&rf, &wf), top = mfd > ls ? mfd : ls;
        if (pfd > top) top = pfd;
        if (uev > top) top = uev;
        if (ms > 1000) ms = 1000;               /* MQTT keepalive / state timing */
        long lms = MS_TO(next_lux);
        if (lms < ms) ms = lms < 0 ? 0 : lms;
        if (fading) {
            long fms = MS_TO(next_fade);
            if (fms < ms) ms = fms < 0 ? 0 : fms;
        }
        struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
        if (select(top + 1, &rf, &wf, NULL, &tv) > 0) {
            mqtt_io(&rf, &wf);
            phone_io(&rf, &wf);
            if (uev >= 0 && FD_ISSET(uev, &rf)) uevent_io(uev);
            if (FD_ISSET(ls, &rf)) {
                int c = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
                if (c >= 0 && !handle(c))
                    close(c);
            }
        }
    }
    wait_flush(1);
    air_shutdown();
    return 0;
}
