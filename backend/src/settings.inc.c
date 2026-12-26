/*
 * Settings store + everything the settings drive. Included by airsvc.c.
 *
 * Store: /data/qpam/settings.conf, key=value lines, every known key (defaults below).
 *   GET /api/settings                      -> {"key":"value",...,"_tz":[...]}
 *   GET /api/settings/set?k=KEY&v=VALUE    store + apply, -> all settings
 *   GET /api/timezones                     -> ["Africa/Abidjan",...]
 *   GET /api/sound/test                    play the chime
 *   GET /api/co2/frc?ppm=420               forced CO2 recalibration
 *   GET /api/system?do=restart|loader|recovery|reset
 *   GET /api/factory/info | /api/factory/status | /api/factory/reset   (qpam-factory)
 *   GET /api/bt/status | /api/bt/power?on= | /api/bt/scan | /api/bt/devices
 *   GET /api/bt/pair?mac= | /api/bt/forget?mac=
 *   GET /api/mqtt/status | /api/mqtt/publish
 * Alerts: thresholds checked on every poll; /api/now carries the active one.
 * MQTT (mqtt.inc.c) and the Home Assistant data link (ha.inc.c) are separate files.
 */
#include <dirent.h>
#include <sys/wait.h>

#define SETTINGS_FILE "/data/qpam/settings.conf"

typedef struct { const char *key, *def; char val[160]; } setting_t;
static setting_t S[] = {
    {"brightness", "60"}, {"auto_bright", "1"}, {"volume", "60"},
    {"quiet_night", "1"},
    {"saver", "5"}, {"saver_style", "readings"}, {"night_off", "0"}, {"batt_pct", "0"},
    {"clock24", "1"}, {"temp_unit", "C"}, {"voc_unit", "etvoc"}, {"standard", "1"},
    {"off_temp", "0"}, {"off_humi", "0"}, {"co2_asc", "1"},
    {"tz", ""}, {"ntp", "1"}, {"name", "qpam-cgs2"},
    {"mqtt", "0"}, {"mqtt_host", ""}, {"mqtt_port", "1883"},
    {"mqtt_user", ""}, {"mqtt_pass", ""},
    {"ha_url", ""}, {"ha_token", ""}, {"ha_user", ""}, {"adb", "1"},
    {"out_on", "0"}, {"out_temp", ""}, {"out_humi", ""}, {"x_ent", ""}, {"x_slot", "3"}, {"x_unit", "hPa"},
    {"mqtt_room", ""}, {"adb_wifi", "0"}, {"ssh", "0"},
    {"ota_repo", "legion1581/qingping-air-monitor-2-firmware"}, {"ota_auto", "1"},
    {"wx_lat", ""}, {"wx_lon", ""}, {"wx_name", ""}, {"wx_fx", "1"},
    {"cruise", "0"}, {"cruise_s", "30"}, {"cruise_fx", "fade"},
    {"pixel_shift", "1"}, {"phone", "0"}, {"sip_server", ""}, {"sip_user", ""}, {"sip_pass", ""}, {"phone_answer", "manual"}, {"ringtone", "trill"},
    {"bt_proxy", "0"}, {"homekit", "0"},
};
#define NS ((int)(sizeof S / sizeof S[0]))

static setting_t *sfind(const char *k)
{
    for (int i = 0; i < NS; i++)
        if (!strcmp(S[i].key, k)) return &S[i];
    return NULL;
}
static const char *sget(const char *k) { setting_t *s = sfind(k); return s ? s->val : ""; }
static int sint(const char *k) { return atoi(sget(k)); }

static int settings_load(void)       /* -> known keys found in the file, -1 without a file */
{
    int n = 0;
    for (int i = 0; i < NS; i++) snprintf(S[i].val, sizeof S[i].val, "%s", S[i].def);
    FILE *f = fopen(SETTINGS_FILE, "r");
    char line[256];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        setting_t *s = sfind(line);
        if (s) { snprintf(s->val, sizeof s->val, "%s", eq + 1); n++; }
    }
    if (!f) return -1;
    fclose(f);
    return n;
}
static void settings_save(void)
{
    mkdir("/data/qpam", 0755);
    FILE *f = fopen(SETTINGS_FILE ".tmp", "w");
    if (!f) return;
    /* every key, defaults too: a later release can change a default without changing yours */
    for (int i = 0; i < NS; i++) fprintf(f, "%s=%s\n", S[i].key, S[i].val);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    rename(SETTINGS_FILE ".tmp", SETTINGS_FILE);
}

/* run a program without a shell, don't wait (SIGCHLD is ignored: no zombies) */
static void spawn(const char *const argv[])
{
    pid_t p = fork();
    if (!p) {
        int n = open("/dev/null", O_RDWR);
        dup2(n, 0); dup2(n, 1); dup2(n, 2);
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
}
/* run and capture stdout (up to len), waits; for quick commands only */
static int capture(const char *const argv[], char *out, size_t len)
{
    int pf[2];
    if (pipe(pf)) return -1;
    pid_t p = fork();
    if (!p) {
        int n = open("/dev/null", O_RDWR);
        dup2(n, 0); dup2(pf[1], 1); dup2(n, 2);
        close(pf[0]);
        alarm(10);
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(pf[1]);
    size_t got = 0;
    ssize_t r;
    while (got < len - 1 && (r = read(pf[0], out + got, len - 1 - got)) > 0) got += r;
    out[got] = 0;
    close(pf[0]);
    if (p > 0) waitpid(p, NULL, 0);   /* SIGCHLD is ignored: reaped by the kernel, status not kept */
    return p > 0 ? 0 : -1;
}

/* ---------------------------------------------------------------- sound */
#define CHIME "/run/qpam/chime.wav"
static void chime_make(void)
{
    struct stat st;
    if (!stat(CHIME, &st)) return;
    mkdir("/run/qpam", 0755);
    const int rate = 48000, n = rate * 7 / 10;
    FILE *f = fopen(CHIME, "wb");
    if (!f) return;
    uint32_t data = (uint32_t)n * 2, riff = 36 + data, sr = rate, br = rate * 2;
    uint16_t pcm = 1, ch = 1, ba = 2, bits = 16;
    uint32_t sixteen = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&sixteen, 4, 1, f); fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&sr, 4, 1, f);
    fwrite(&br, 4, 1, f); fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    for (int i = 0; i < n; i++) {           /* two soft bell tones: E6 then B5, each decaying */
        double t = (double)i / rate, v = 0;
        if (t < 0.35) v = sin(2 * M_PI * 1318.5 * t) * exp(-t * 7);
        else { double u = t - 0.3; v = sin(2 * M_PI * 987.8 * u) * exp(-u * 6); }
        if (t < 0.005) v *= t / 0.005;
        int16_t s = (int16_t)(v * 0.6 * 32767);
        fwrite(&s, 2, 1, f);
    }
    fclose(f);
}
/* Volume 0..100 -> RK817 DAC gain. The DAC control spans -95 dB .. -1.1 dB in 0.375 dB steps; a
 * percentage of that raw range (amixer "60%") puts 60 at -38 dB and everything under 50 out of
 * hearing. Map loudness instead: 40*log10(v/100) dB, so 100 = full, 50 = -12 dB, 20 = -28 dB,
 * 10 = -40 dB, 1 = -80 dB; 0 = the lowest step. */
static void apply_volume(void)
{
    char raw[16];
    int v = sint("volume");
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    double g = v ? 40.0 * log10(v / 100.0) : -95.0;
    /* the register attenuates 0.375 dB per step; steps 0..2 are not allowed (top = 3 = -1.125 dB).
     * The ALSA control is inverted: value = 255 - register. Set it raw: its dB table is off. */
    int reg = (int)lround(-g / 0.375);
    if (reg < 3) reg = 3;
    if (reg > 255) reg = 255;
    snprintf(raw, sizeof raw, "%d", 255 - reg);
    const char *a[] = {"/usr/bin/amixer", "-q", "-c", "0", "sset", "DAC", raw, NULL};
    spawn(a);
}
static void play_chime(void)
{
    if (sint("volume") <= 0) return;
    chime_make();
    const char *a[] = {"/usr/bin/aplay", "-q", "-D", "qpam_spk", CHIME, NULL};
    spawn(a);
}

/* ---------------------------------------------------------------- time, name */
static void apply_tz(void)
{
    const char *tz = sget("tz");
    char path[200];
    if (!tz[0] || strstr(tz, "..")) { unsetenv("TZ"); tzset(); return; }
    snprintf(path, sizeof path, "/usr/share/zoneinfo/%s", tz);
    if (access(path, R_OK)) return;
    const char *a[] = {"/usr/bin/timedatectl", "set-timezone", tz, NULL};
    spawn(a);
    char env[220];
    snprintf(env, sizeof env, ":%s", path);
    setenv("TZ", env, 1);
    tzset();
}
static void apply_ntp(void)
{
    const char *a[] = {"/usr/bin/timedatectl", "set-ntp", sint("ntp") ? "true" : "false", NULL};
    spawn(a);
}
static int name_ok(const char *n)
{
    if (!n[0] || strlen(n) > 63 || n[0] == '-') return 0;
    for (const char *p = n; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '-') return 0;
    return 1;
}
static void apply_name(void)
{
    const char *n = sget("name");
    if (!name_ok(n)) return;
    char cur[128] = "";
    gethostname(cur, sizeof cur);
    if (!strcmp(cur, n)) return;
    const char *a[] = {"/usr/bin/hostnamectl", "set-hostname", n, NULL};
    spawn(a);
    const char *b2[] = {"/usr/bin/bluetoothctl", "system-alias", n, NULL};
    spawn(b2);
}
/* adb: USB (qpam-usb) and, with adb_wifi, also TCP 5555 (ADBD_PORT, read by qpam-usb from
 * /run/qpam/adb-wifi). Debian's adbd has no key authentication. At boot only acts when Wi-Fi
 * adb is on (qpam-usb started before /data was mounted, USB only). */
/* adbd already listens on TCP 5555 (Wi-Fi debugging up) */
static int adb_tcp_up(void)
{
    const char *fs[] = {"/proc/net/tcp", "/proc/net/tcp6"};
    char line[256];
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(fs[i], "r");
        while (f && fgets(line, sizeof line, f)) {
            char *c = strchr(line, ':');                /* "  0: ADDR:PORT REM:PORT ST" */
            if (!c || !(c = strchr(c + 1, ':'))) continue;
            unsigned port, st;
            char rem[64];
            if (sscanf(c + 1, "%x %63s %x", &port, rem, &st) == 3 && port == 5555 && st == 0x0A) { fclose(f); return 1; }
        }
        if (f) fclose(f);
    }
    return 0;
}
static void apply_adb_x(int boot)
{
    int usb = sint("adb"), wifi = sint("adb_wifi");
    mkdir("/run/qpam", 0755);
    if (wifi) { FILE *f = fopen("/run/qpam/adb-wifi", "w"); if (f) fclose(f); }
    else unlink("/run/qpam/adb-wifi");
    /* at start, restart adbd only to add Wi-Fi: a restart drops open adb sessions, and the
       back end restarts more often than the monitor (qpam-custom apply) */
    if (boot && (!wifi || adb_tcp_up())) return;
    const char *a[] = {"/usr/bin/systemctl", usb || wifi ? "restart" : "stop", "qpam-usb.service", NULL};
    spawn(a);
}
static void apply_adb(void) { apply_adb_x(0); }
/* SSH (dropbear, key-only, qpam-ssh.service) */
static void apply_ssh_x(int boot)
{
    if (boot && !sint("ssh")) return;
    /* start, never restart: a restart would drop open SSH sessions (airsvc restarts often) */
    const char *a[] = {"/usr/bin/systemctl", sint("ssh") ? "start" : "stop", "qpam-ssh.service", NULL};
    spawn(a);
}
/* defined later (ha.inc.c / mqtt.inc.c) */
static void ha_logout_quiet(void);
static void ha_kick(void);
static void mqtt_dirty(void);
static void apply_air(void)
{
    air_set_options(strtof(sget("off_temp"), NULL), strtof(sget("off_humi"), NULL), sint("standard"));
}

/* ---------------------------------------------------------------- display conversion */
/* Values stay canonical (°C, eTVOC) inside; only what the UI shows is converted. */
static float etvoc_to_index(float e)
{
    static float tab[501];
    static int init;
    if (!init) {
        for (int i = 0; i <= 500; i++) {
            double v = i, x = (log(501.0 - v) - 6.24) * -2215.4 * 0.8;
            if (x > 218) x = sqrt(x / 200) * 200;
            double r = floor(501.0 - exp(x / -2215.4 + 6.24) + 0.5);
            tab[i] = (float)(r < 0 ? 0 : r > 500 ? 500 : r);
        }
        init = 1;
    }
    for (int i = 0; i <= 500; i++)
        if (tab[i] >= e) return (float)i;
    return 500;
}
static int temp_f(void) { return sget("temp_unit")[0] == 'F'; }
static int voc_idx(void) { return !strcmp(sget("voc_unit"), "index"); }
/* pressure (AIR_PRESS) is kept in hPa and shown in the unit of the Home Assistant sensor it comes from */
static const struct { const char *u; int dp; float hpa; } X_UNITS[] = {
    {"hPa", 0, 1}, {"mbar", 0, 1}, {"Pa", 0, .01f}, {"kPa", 1, 10}, {"cbar", 1, 10}, {"bar", 3, 1000},
    {"mmHg", 0, 1.333224f}, {"inHg", 2, 33.86389f}, {"psi", 1, 68.94757f},
};
static int x_unit_i(const char *u)
{
    for (int i = 0; i < (int)(sizeof X_UNITS / sizeof X_UNITS[0]); i++) if (!strcmp(u, X_UNITS[i].u)) return i;
    return -1;
}
static int x_unit_dp(const char *u) { int i = x_unit_i(u); return i < 0 ? -1 : X_UNITS[i].dp; }
static int x_unit_ok(const char *u) { return x_unit_i(u) >= 0; }
static float x_unit_hpa(const char *u) { int i = x_unit_i(u); return i < 0 ? 1 : X_UNITS[i].hpa; }
static char g_xunit[16] = "hPa";   /* the unit of the chosen HA pressure sensor */

static float cv(int s, float v)
{
    if ((s == AIR_TEMP || s == AIR_OTEMP) && temp_f()) return v * 9.0f / 5.0f + 32.0f;
    if (s == AIR_TVOC && voc_idx()) return etvoc_to_index(v);
    if (s == AIR_PRESS) return v / x_unit_hpa(g_xunit);
    return v;
}
static const char *cv_unit(int s, const char *u)
{
    if ((s == AIR_TEMP || s == AIR_OTEMP) && temp_f()) return "°F";
    if (s == AIR_TVOC) return voc_idx() ? "Index" : u;
    if (s == AIR_PRESS) return g_xunit;
    return u;
}
static const char *cv_name(int s, const char *n)
{
    return s == AIR_TVOC && voc_idx() ? "VOC" : n;
}
static void cv_format(int s, float v, int valid, char *out, int len)
{
    if (s == AIR_PRESS && valid) { int dp = x_unit_dp(g_xunit); snprintf(out, len, "%.*f", dp < 0 ? 0 : dp, cv(s, v)); return; }
    air_reading_t r = {cv(s, v), valid};
    air_format((air_sensor_t)s, &r, out, len);
}

/* ---------------------------------------------------------------- MQTT (3.1.1, QoS 0) */
/* MQTT lives in mqtt.inc.c (persistent connection in the main loop) */
static char mqtt_status[160] = "Off";
static void mqtt_status_read(void);
static void mqtt_kick(void);
static void mqtt_publish_now(void);
static void phone_apply(void);

/* ---------------------------------------------------------------- Bluetooth (bluetoothctl) */
#define BTCTL "/usr/bin/bluetoothctl"
#define BTSCAN "/run/qpam/btscan.log"
static time_t bt_scan_until;
/* Bluetooth proxy for Home Assistant (cog/btproxy, qpam-btproxy.service). It scans on its own HCI
   socket: before bluetoothd scans or pairs it is asked to step aside for 14 s (SIGUSR1). */
static void btproxy_apply(int boot)
{
    int on = sint("bt_proxy");
    if (boot && !on) return;
    mkdir("/run/qpam", 0755);
    FILE *f = fopen("/run/qpam/btproxy.name", "w");
    if (f) { fprintf(f, "%s%sAir Monitor 2\n", sget("mqtt_room"), *sget("mqtt_room") ? " " : ""); fclose(f); }
    if (on && !boot) { const char *p[] = {BTCTL, "power", "on", NULL}; spawn(p); }
    const char *a[] = {"/usr/bin/systemctl", !on ? "stop" : boot ? "start" : "restart", "--no-block", "qpam-btproxy.service", NULL};
    spawn(a);
}
static void homekit_apply(int boot);
static void btproxy_aside(void)     /* in a child, just before bluetoothctl */
{
    if (sint("bt_proxy") && system("/usr/bin/systemctl kill -s USR1 qpam-btproxy.service >/dev/null 2>&1")) {}
    if (sint("bt_proxy")) usleep(300000);
}
static void api_bt_status(buf_t *b)
{
    char out[2048];
    const char *a[] = {BTCTL, "show", NULL};
    capture(a, out, sizeof out);
    int powered = strstr(out, "Powered: yes") != NULL;
    char addr[32] = "", alias[96] = "";
    char *c = strstr(out, "Controller ");
    if (c) sscanf(c + 11, "%31s", addr);
    c = strstr(out, "Alias: ");
    if (c) sscanf(c + 7, "%95[^\n]", alias);
    bprintf(b, "{\"available\":%s,\"powered\":%d,\"scanning\":%d,\"addr\":", addr[0] ? "true" : "false", powered,
            time(NULL) < bt_scan_until);
    bstr(b, addr);
    bput(b, ",\"name\":", 8);
    bstr(b, alias);
    char st[512] = "";
    FILE *f = sint("bt_proxy") ? fopen("/run/qpam/btproxy.json", "r") : NULL;
    if (f) { if (!fgets(st, sizeof st, f)) st[0] = 0; fclose(f); }
    st[strcspn(st, "\n")] = 0;
    bprintf(b, ",\"proxy\":%s}", st[0] == '{' ? st : "null");
}
static int mac_ok(const char *m)
{
    if (strlen(m) != 17) return 0;
    for (int i = 0; i < 17; i++)
        if (i % 3 == 2 ? m[i] != ':' : !isxdigit((unsigned char)m[i])) return 0;
    return 1;
}
static void api_bt_devices(buf_t *b)
{
    /* paired first (bluetoothctl devices Paired), then everything seen while scanning */
    char out[8192], paired[4096];
    const char *a[] = {BTCTL, "devices", NULL}, *p[] = {BTCTL, "devices", "Paired", NULL};
    capture(a, out, sizeof out);
    capture(p, paired, sizeof paired);
    /* RSSI per device from the scan log: "[CHG] Device MAC RSSI: 0x... (-59)" / "[NEW] Device MAC name" */
    char *log = NULL;
    FILE *f = fopen(BTSCAN, "r");
    if (f) {
        log = malloc(65536);
        size_t n = fread(log, 1, 65535, f);
        log[n] = 0;
        fclose(f);
    }
    bput(b, "{\"devices\":[", 12);
    int first = 1;
    for (char *line = strtok(out, "\n"); line; line = strtok(NULL, "\n")) {
        char mac[18], name[128] = "";
        if (sscanf(line, "Device %17s %127[^\n]", mac, name) < 1 || !mac_ok(mac)) continue;
        int rssi = 0;
        if (log) {
            char key[48];
            snprintf(key, sizeof key, "Device %s RSSI:", mac);
            for (char *q = log; (q = strstr(q, key)); q++) {
                char *par = strchr(q, '(');
                if (par) rssi = atoi(par + 1);
            }
        }
        int pd = strstr(paired, mac) != NULL;
        /* names that are just the address (no name broadcast) are listed last by the UI */
        bprintf(b, "%s{\"mac\":\"%s\",\"name\":", first ? "" : ",", mac);
        bstr(b, name);
        bprintf(b, ",\"rssi\":%d,\"paired\":%d}", rssi, pd);
        first = 0;
    }
    bput(b, "]}", 2);
    free(log);
}
static void bt_scan(void)
{
    if (time(NULL) < bt_scan_until) return;
    bt_scan_until = time(NULL) + 12;
    mkdir("/run/qpam", 0755);
    pid_t p = fork();
    if (!p) {
        int o = open(BTSCAN, O_WRONLY | O_CREAT | O_TRUNC, 0644), n = open("/dev/null", O_RDWR);
        dup2(n, 0); dup2(o, 1); dup2(n, 2);
        btproxy_aside();
        execl(BTCTL, "bluetoothctl", "--timeout", "12", "scan", "on", (char *)NULL);
        _exit(127);
    }
}
static void bt_action(buf_t *b, const char *what, const char *mac)
{
    if (!mac_ok(mac)) { bprintf(b, "{\"ok\":false}"); return; }
    if (!strcmp(what, "pair")) {
        /* pair, trust, connect in the background; most devices pair as "just works" */
        pid_t p = fork();
        if (!p) {
            int n = open("/dev/null", O_RDWR);
            dup2(n, 0); dup2(n, 1); dup2(n, 2);
            alarm(40);
            btproxy_aside();
            pid_t c = fork();
            if (!c) { execl(BTCTL, "bluetoothctl", "--timeout", "20", "pair", mac, (char *)NULL); _exit(127); }
            waitpid(c, NULL, 0);
            if (!(c = fork())) { execl(BTCTL, "bluetoothctl", "trust", mac, (char *)NULL); _exit(127); }
            waitpid(c, NULL, 0);
            execl(BTCTL, "bluetoothctl", "--timeout", "10", "connect", mac, (char *)NULL);
            _exit(127);
        }
    } else {
        const char *a[] = {BTCTL, "remove", mac, NULL};
        spawn(a);
    }
    bprintf(b, "{\"ok\":true}");
}

/* ---------------------------------------------------------------- API */
static void settings_json(buf_t *b)
{
    bput(b, "{", 1);
    for (int i = 0; i < NS; i++) {
        if (i) bput(b, ",", 1);
        bstr(b, S[i].key);
        bput(b, ":", 1);
        int secret = !strcmp(S[i].key, "mqtt_pass") || !strcmp(S[i].key, "ha_token") || !strcmp(S[i].key, "sip_pass");
        bstr(b, !secret ? S[i].val : S[i].val[0] ? "********" : "");
    }
    char host[128] = "";
    gethostname(host, sizeof host);
    mqtt_status_read();
    bput(b, ",\"_mqtt_status\":", 16);
    bstr(b, mqtt_status);
    /* current time zone (as the system has it) for the Date & time page */
    char tz[128] = "", out[512];
    const char *a[] = {"/usr/bin/timedatectl", "show", "-p", "Timezone", "-p", "NTPSynchronized", NULL};
    capture(a, out, sizeof out);
    char *z = strstr(out, "Timezone=");
    if (z) sscanf(z + 9, "%127s", tz);
    bput(b, ",\"_tz\":", 7);
    bstr(b, tz);
    bprintf(b, ",\"_synced\":%d}", strstr(out, "NTPSynchronized=yes") != NULL);
}

static void settings_apply(const char *k)
{
    mqtt_dirty();
    if (!strcmp(k, "volume")) apply_volume();
    else if (!strcmp(k, "tz")) apply_tz();
    else if (!strcmp(k, "ntp")) apply_ntp();
    else if (!strcmp(k, "name")) { apply_name(); mqtt_kick(); }
    else if (!strcmp(k, "adb") || !strcmp(k, "adb_wifi")) apply_adb();
    else if (!strcmp(k, "ssh")) apply_ssh_x(0);
    else if (!strcmp(k, "ha_url")) ha_logout_quiet();
    else if (!strncmp(k, "out_", 4) || !strncmp(k, "x_", 2)) ha_kick();
    else if (!strcmp(k, "co2_asc")) air_co2_asc(sint("co2_asc"));
    else if (!strcmp(k, "off_temp") || !strcmp(k, "off_humi") || !strcmp(k, "standard")) apply_air();
    else if (!strncmp(k, "mqtt", 4)) mqtt_kick();
    else if (!strcmp(k, "phone") || !strncmp(k, "sip_", 4) || !strcmp(k, "phone_answer") || !strcmp(k, "ringtone")) phone_apply();
    else if (!strcmp(k, "bt_proxy")) btproxy_apply(0);
    else if (!strcmp(k, "homekit")) homekit_apply(0);
    else if (!strcmp(k, "auto_bright")) { g_auto = sint("auto_bright"); }
}

static void settings_boot(void)
{
    /* a file from an older release keeps only what differed from its defaults: write it out
       in full once, so those values stay when a default changes */
    int n = settings_load();
    /* the firmware repository was renamed: move monitors that still point at the old name */
    setting_t *repo = sfind("ota_repo");
    if (repo && !strcmp(repo->val, "legion1581/qingping-air-monitor-firmware")) {
        snprintf(repo->val, sizeof repo->val, "%s", repo->def);
        n = 0;
    }
    if (n >= 0 && n < NS) settings_save();
    if (x_unit_ok(sget("x_unit"))) snprintf(g_xunit, sizeof g_xunit, "%s", sget("x_unit"));
    g_auto = sint("auto_bright");
    if (!g_auto) air_set_brightness(sint("brightness"));
    apply_volume();
    apply_tz();
    apply_name();
    apply_air();
    apply_adb_x(1);
    apply_ssh_x(1);
    btproxy_apply(1);
    homekit_apply(1);
    air_co2_asc(sint("co2_asc"));
    chime_make();
}

static int zone_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void api_timezones(buf_t *b)
{
    static const char *R[] = {"Africa", "America", "Antarctica", "Asia", "Atlantic", "Australia",
                              "Europe", "Indian", "Pacific"};
    char *z[700];
    int n = 0;
    for (unsigned r = 0; r < sizeof R / sizeof R[0]; r++) {
        char d[96];
        snprintf(d, sizeof d, "/usr/share/zoneinfo/%s", R[r]);
        DIR *dp = opendir(d);
        struct dirent *e;
        while (dp && (e = readdir(dp)) && n < 690) {
            if (e->d_name[0] == '.' || e->d_type == DT_DIR) continue;
            char *s = malloc(strlen(R[r]) + strlen(e->d_name) + 2);
            sprintf(s, "%s/%s", R[r], e->d_name);
            z[n++] = s;
        }
        /* America/Argentina/..., America/Indiana/...: one level deeper */
        if (dp) {
            rewinddir(dp);
            while ((e = readdir(dp)) && n < 690) {
                if (e->d_name[0] == '.' || e->d_type != DT_DIR) continue;
                char d2[400];
                snprintf(d2, sizeof d2, "%s/%s", d, e->d_name);
                DIR *dp2 = opendir(d2);
                struct dirent *e2;
                while (dp2 && (e2 = readdir(dp2)) && n < 690) {
                    if (e2->d_name[0] == '.') continue;
                    char *s = malloc(strlen(R[r]) + strlen(e->d_name) + strlen(e2->d_name) + 3);
                    sprintf(s, "%s/%s/%s", R[r], e->d_name, e2->d_name);
                    z[n++] = s;
                }
                if (dp2) closedir(dp2);
            }
            closedir(dp);
        }
    }
    qsort(z, n, sizeof z[0], zone_cmp);
    bput(b, "[\"UTC\"", 6);
    for (int i = 0; i < n; i++) { bput(b, ",", 1); bstr(b, z[i]); free(z[i]); }
    bput(b, "]", 1);
}

static void api_system(buf_t *b, const char *q)
{
    char what[16] = "";
    qstr(q, "do", what, sizeof what);
    bprintf(b, "{\"ok\":true}");
    if (!strcmp(what, "reset")) {
        /* erase user data: settings, history, browser data (HA login), saved Wi-Fi, /data/custom */
        air_clear_history();
        unlink(SETTINGS_FILE);
        FILE *f = fopen("/run/qpam/wifi-empty.conf", "w");
        if (f) { fputs("# reset\n", f); fclose(f); }
        const char *w[] = {"/usr/local/sbin/qpam-bootctl", "wifi-save", "/run/qpam/wifi-empty.conf", NULL};
        char o[64];
        capture(w, o, sizeof o);
        const char *r[] = {"/bin/sh", "-c", "sleep 1; rm -rf /data/ui /data/qpam /data/custom; sync; systemctl reboot", NULL};
        spawn(r);
    } else if (!strcmp(what, "recovery")) {
        const char *r[] = {"/bin/sh", "-c", "sleep 1; sync; systemctl reboot --reboot-argument=recovery", NULL};
        spawn(r);
    } else if (!strcmp(what, "loader")) {
        const char *r[] = {"/bin/sh", "-c", "sleep 1; sync; systemctl reboot --reboot-argument=loader", NULL};
        spawn(r);
    } else if (!strcmp(what, "restart")) {
        const char *r[] = {"/bin/sh", "-c", "sleep 1; sync; systemctl reboot", NULL};
        spawn(r);
    }
}

/* returns 1 if handled */
static int settings_route(const char *url, const char *q, buf_t *b)
{
    if (!strcmp(url, "/api/settings")) settings_json(b);
    else if (!strcmp(url, "/api/settings/set")) {
        char k[32], v[160];
        qstr(q, "k", k, sizeof k);
        qstr(q, "v", v, sizeof v);
        setting_t *s = sfind(k);
        if (s && !strchr(v, '\n') && (strcmp(k, "name") || name_ok(v)) &&
            strcmp(k, "ha_token") && (strcmp(k, "mqtt_pass") || strcmp(v, "********")) &&
            (strcmp(k, "sip_pass") || strcmp(v, "********"))) {
            int changed = strcmp(s->val, v) != 0;
            snprintf(s->val, sizeof s->val, "%s", v);
            settings_save();
            if (changed || strcmp(k, "ha_url")) settings_apply(k);
        }
        settings_json(b);
    } else if (!strcmp(url, "/api/timezones")) api_timezones(b);
    else if (!strcmp(url, "/api/sound/test")) { play_chime(); bprintf(b, "{\"ok\":true}"); }
    else if (!strcmp(url, "/api/co2/frc")) {
        int ppm = qint(q, "ppm", 420), corr = 0;
        int rc = ppm >= 300 && ppm <= 2000 ? air_co2_frc(ppm, &corr) : -1;
        bprintf(b, "{\"ok\":%s,\"correction\":%d}", rc ? "false" : "true", corr);
    } else if (!strcmp(url, "/api/system")) api_system(b, q);
    else if (!strcmp(url, "/api/factory/info") || !strcmp(url, "/api/factory/status")) {
        const char *a[] = {"/usr/local/sbin/qpam-factory", url + 13, NULL};
        char o[512];
        capture(a, o, sizeof o);
        o[strcspn(o, "\n")] = 0;
        bprintf(b, "%s", o[0] == '{' ? o : "{\"ok\":0}");
    } else if (!strcmp(url, "/api/factory/reset")) {
        /* the browser data goes with /data; the reset runs on its own, then restarts */
        FILE *f = fopen("/run/qpam/factory.json", "w");
        if (f) { fputs("{\"state\":\"checking\",\"msg\":\"Starting\"}\n", f); fclose(f); }
        const char *r[] = {"/bin/sh", "-c", "exec /usr/local/sbin/qpam-factory reset >/run/qpam/factory.log 2>&1", NULL};
        spawn(r);
        bprintf(b, "{\"ok\":true}");
    }
    /* Recovery menu (qpam-recovery): state, the log of the failed boot, actions */
    else if (!strcmp(url, "/api/recovery/state")) {
        const char *a[] = {"/usr/local/sbin/qpam-recovery", "state", NULL};
        char o[1024];
        capture(a, o, sizeof o);
        o[strcspn(o, "\n")] = 0;
        bprintf(b, "%s", o[0] == '{' ? o : "{\"recovery\":0}");
    } else if (!strcmp(url, "/api/recovery/log")) {
        const char *a[] = {"/usr/local/sbin/qpam-recovery", "log", NULL};
        size_t n = 1 << 20;
        char *o = malloc(n);
        if (o) capture(a, o, n);
        bprintf(b, "{\"text\":");
        bstr(b, o ? o : "");
        bprintf(b, "}");
        free(o);
    } else if (!strcmp(url, "/api/recovery/do")) {
        char what[16] = "", slot[4] = "";
        qstr(q, "a", what, sizeof what);
        qstr(q, "s", slot, sizeof slot);
        int ok = !strcmp(what, "boot") || !strcmp(what, "poweroff") ||
                 (!strcmp(what, "try") && (!strcmp(slot, "a") || !strcmp(slot, "b")));
        if (ok) {
            const char *r[] = {"/usr/local/sbin/qpam-recovery", what, slot, NULL};
            spawn(r);
        }
        bprintf(b, "{\"ok\":%s}", ok ? "true" : "false");
    }
    else if (!strcmp(url, "/api/bt/status")) api_bt_status(b);
    else if (!strcmp(url, "/api/bt/power")) {
        const char *a[] = {BTCTL, "power", qint(q, "on", 1) ? "on" : "off", NULL};
        char o[256];
        capture(a, o, sizeof o);
        api_bt_status(b);
    } else if (!strcmp(url, "/api/bt/scan")) { bt_scan(); bprintf(b, "{\"ok\":true}"); }
    else if (!strcmp(url, "/api/bt/devices")) api_bt_devices(b);
    else if (!strcmp(url, "/api/bt/pair") || !strcmp(url, "/api/bt/forget")) {
        char mac[24];
        qstr(q, "mac", mac, sizeof mac);
        bt_action(b, url + 8, mac);
    } else if (!strcmp(url, "/api/mqtt/publish")) { mqtt_publish_now(); bprintf(b, "{\"ok\":true}"); }
    else return 0;
    return 1;
}
