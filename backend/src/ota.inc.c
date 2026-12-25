/*
 * Software update (OTA) from GitHub releases: the work is done by the shell
 * tool /usr/local/sbin/qpam-ota (curl + dd), run as a child; it writes its
 * status JSON to /run/qpam/ota.json, which the UI polls through /api/ota/status.
 * A daily check runs when "ota_auto" is on.
 */
#define OTA_TOOL "/usr/local/sbin/qpam-ota"
#define OTA_JSON "/run/qpam/ota.json"
static pid_t ota_pid;
static time_t ota_last_check;

static int ota_busy(void)
{
    if (ota_pid > 0 && kill(ota_pid, 0) == 0) return 1;
    ota_pid = 0;
    return 0;
}

static void ota_spawn(const char *cmd)
{
    if (ota_busy()) return;
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int fd = open("/run/qpam/ota.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); }
        execl("/bin/sh", "sh", OTA_TOOL, cmd, sget("ota_repo"), (char *)NULL);
        _exit(127);
    }
    if (p > 0) ota_pid = p;
}

/* "state" and "new" fields of the status file, for api_now */
static void ota_field(const char *js, const char *key, char *out, size_t n)
{
    char k[24];
    snprintf(k, sizeof k, "\"%s\":\"", key);
    const char *p = strstr(js, k);
    out[0] = 0;
    if (!p) return;
    p += strlen(k);
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < n) out[i++] = *p++;
    out[i] = 0;
}

/* the updater writes its pid: is it still running? (a local install from adb runs outside airsvc) */
static int ota_alive(const char *js)
{
    const char *p = strstr(js, "\"pid\":");
    int pid = p ? atoi(p + 6) : 0;
    return pid > 1 && kill(pid, 0) == 0;
}
static int ota_active_state(const char *st)
{
    return !strcmp(st, "preparing") || !strcmp(st, "downloading") || !strcmp(st, "verifying") ||
           !strcmp(st, "installing");
}

static void ota_status(buf_t *b)
{
    char js[4096] = "", file[256], tot[32];
    if (slurp(OTA_JSON, js, sizeof js) <= 0) {
        FILE *rf = fopen("/etc/qpam-release", "r");
        char l[128], ver[32] = "?";
        while (rf && fgets(l, sizeof l, rf)) if (!strncmp(l, "VERSION=", 8)) sscanf(l + 8, "%31s", ver);
        if (rf) fclose(rf);
        snprintf(js, sizeof js, "{\"state\":\"idle\",\"cur\":\"%s\"}", ver);
    }
    char *e = strrchr(js, '}');
    if (!e) { bprintf(b, "{\"state\":\"idle\"}"); return; }
    *e = 0;
    bput(b, js, strlen(js));
    /* download progress from the size of the partial file, after the files before it (base) */
    ota_field(js, "file", file, sizeof file);
    const char *t = strstr(js, "\"total\":");
    long total = t ? atol(t + 8) : 0;
    const char *bs = strstr(js, "\"base\":");
    long base = bs ? atol(bs + 7) : 0;
    struct stat st;
    if (file[0] && total > 0)
        bprintf(b, ",\"got\":%ld", base + (stat(file, &st) == 0 ? (long)st.st_size : 0L));
    (void)tot;
    bprintf(b, ",\"alive\":%d", ota_alive(js));
    char slot[16] = "";
    if (slurp("/run/qpam-slot", slot, sizeof slot) > 0) slot[strcspn(slot, "\n")] = 0;
    bprintf(b, ",\"busy\":%d,\"slot\":", ota_busy());
    bstr(b, slot);
    bprintf(b, ",\"repo\":");
    bstr(b, sget("ota_repo"));
    bprintf(b, ",\"auto\":%d}", atoi(sget("ota_auto")));
}

/* adds ,"upd":"<version>" when an update is waiting (a dot on the gear icon), and
 * ,"ota":"<state>" while one is being installed (the UI then shows the update screen) */
static void ota_now_json(buf_t *b)
{
    char js[4096], st[24], nv[32];
    if (slurp(OTA_JSON, js, sizeof js) <= 0) return;
    ota_field(js, "state", st, sizeof st);
    if (ota_active_state(st) && ota_alive(js)) {
        bprintf(b, ",\"ota\":");
        bstr(b, st);
        return;
    }
    if (strcmp(st, "available") && strcmp(st, "ready") && strcmp(st, "usb")) return;
    ota_field(js, "new", nv, sizeof nv);
    bprintf(b, ",\"upd\":");
    bstr(b, nv);
}

static void ota_tick(void)
{
    time_t now = time(NULL);
    if (now < 1700000000) return;                 /* no clock yet */
    if (!ota_last_check) { ota_last_check = now - 86400 + 600; return; }  /* first check 10 min after boot */
    if (now - ota_last_check < 86400) return;
    ota_last_check = now;
    if (atoi(sget("ota_auto")) && sget("ota_repo")[0]) ota_spawn("check");
}

static int ota_route(const char *url, const char *q, buf_t *b)
{
    (void)q;
    if (strncmp(url, "/api/ota/", 9)) return 0;
    const char *c = url + 9;
    if (!strcmp(c, "status")) ota_status(b);
    else if (!strcmp(c, "check") || !strcmp(c, "install")) {
        if (!sget("ota_repo")[0]) { bprintf(b, "{\"ok\":false,\"err\":\"No update source set\"}"); return 1; }
        int busy = ota_busy();
        if (!busy) { ota_last_check = time(NULL); ota_spawn(c); }
        bprintf(b, "{\"ok\":%s}", busy ? "false,\"err\":\"An update task is already running\"" : "true");
    } else if (!strcmp(c, "restart")) {
        bprintf(b, "{\"ok\":true}");
        if (fork() == 0) { setsid(); sleep(1); execl("/bin/systemctl", "systemctl", "reboot", (char *)NULL); _exit(1); }
    } else bprintf(b, "{\"ok\":false,\"err\":\"unknown\"}");
    return 1;
}

/* ---- Home Assistant firmware update entity (MQTT discovery "update") ----
 * State JSON on qpam/<node>/update (retained): installed_version, latest_version, title,
 * release_summary (the release's short notes), release_url, in_progress and
 * update_percentage (the update screen's stages: download 0-60 %, check 60-70 %, write
 * 70-100 %; from a local file: check 0-15 %, write 15-100 %). "install" on set/update runs the
 * same install as the Settings page; the update screen follows it and restarts the monitor.
 * The "Check for update" button runs a check (Home Assistant's update entity has none). */
static int mq_update_discovery(const char *dev)
{
    const char *node = sget("name");
    char t[200], p[1400], st[120], c1[140];
    mq_topic(st, sizeof st, "update");
    mq_topic(c1, sizeof c1, "set/update");
    snprintf(t, sizeof t, "homeassistant/update/%s/firmware/config", node);
    snprintf(p, sizeof p, "{\"name\":\"Firmware\",\"uniq_id\":\"%s_firmware\",\"dev_cla\":\"firmware\","
             "\"stat_t\":\"%s\",\"cmd_t\":\"%s\",\"pl_inst\":\"install\",\"ent_cat\":\"config\",%s}",
             node, st, c1, dev);
    if (mq_pub(t, p, 1)) return -1;
    mq_topic(c1, sizeof c1, "set/update_check");
    snprintf(t, sizeof t, "homeassistant/button/%s/update_check/config", node);
    snprintf(p, sizeof p, "{\"name\":\"Check for update\",\"uniq_id\":\"%s_update_check\",\"icon\":\"mdi:update\","
             "\"cmd_t\":\"%s\",\"pl_prs\":\"PRESS\",\"ent_cat\":\"config\",%s}", node, c1, dev);
    return mq_pub(t, p, 1);
}

static int mq_update_pub(int force)
{
    static char last[600];
    static time_t last_t;
    if (mq_fd < 0 || mq_state != 3) return 0;
    char js[4096] = "", state[24] = "", nv[32] = "", notes[300] = "", src[16] = "", file[256] = "";
    if (slurp(OTA_JSON, js, sizeof js) > 0) {
        ota_field(js, "state", state, sizeof state);
        ota_field(js, "new", nv, sizeof nv);
        ota_field(js, "notes", notes, sizeof notes);
        ota_field(js, "src", src, sizeof src);
        ota_field(js, "file", file, sizeof file);
    }
    /* Home Assistant refuses a release_summary over 255 characters: cut at a UTF-8 boundary */
    if (strlen(notes) > 240) {
        size_t n = 240;
        while (n > 0 && ((unsigned char)notes[n] & 0xC0) == 0x80) n--;
        notes[n] = 0;
    }
    const char *cur = fw_version();
    int active = ota_active_state(state) && ota_alive(js);
    int offered = nv[0] && (active || !strcmp(state, "available") || !strcmp(state, "ready") || !strcmp(state, "usb"));
    const char *latest = offered ? nv : cur;
    int pct = -1;
    if (active) {
        const char *t = strstr(js, "\"total\":"), *g = strstr(js, "\"got\":"), *bs = strstr(js, "\"base\":");
        double total = t ? atof(t + 8) : 0, got = 0;
        struct stat sb;
        if (g) got = atof(g + 6);
        else if (file[0] && stat(file, &sb) == 0) got = (bs ? atof(bs + 7) : 0) + (double)sb.st_size;
        double f = total > 0 ? got / total : 0, lo = 0, hi = 0;
        if (f > 1) f = 1;
        int local = !strcmp(src, "local");
        if (!strcmp(state, "downloading")) { lo = 0; hi = local ? 0 : .6; }
        else if (!strcmp(state, "verifying")) { lo = local ? 0 : .6; hi = local ? .15 : .7; }
        else if (!strcmp(state, "installing")) { lo = local ? .15 : .7; hi = 1; }
        pct = (int)((lo + (hi - lo) * f) * 100 + .5);
    }
    char sig[600];
    snprintf(sig, sizeof sig, "%s|%s|%d|%d|%s", cur, latest, active, pct, notes);
    time_t now = time(NULL);
    if (!force && !strcmp(sig, last)) return 0;
    /* percentage steps at most every 2 s; state changes go out at once */
    if (!force && active && !strncmp(sig, last, strlen(cur) + strlen(latest) + 4) && now - last_t < 2) return 0;
    snprintf(last, sizeof last, "%s", sig);
    last_t = now;
    buf_t b = {0};
    bprintf(&b, "{\"installed_version\":");
    bstr(&b, cur);
    bprintf(&b, ",\"latest_version\":");
    bstr(&b, latest);
    bprintf(&b, ",\"title\":\"Air Monitor 2 firmware\",\"release_summary\":");
    bstr(&b, offered && notes[0] ? notes : "");
    bprintf(&b, ",\"release_url\":");
    char url[200];
    snprintf(url, sizeof url, "https://github.com/%s/releases/tag/v%s", sget("ota_repo"), latest);
    bstr(&b, sget("ota_repo")[0] ? url : "");
    bprintf(&b, ",\"in_progress\":%s,\"update_percentage\":", active ? "true" : "false");
    if (pct >= 0) bprintf(&b, "%d}", pct); else bprintf(&b, "null}");
    char st[120];
    mq_topic(st, sizeof st, "update");
    int r = mq_pub(st, b.p, 1);
    free(b.p);
    return r;
}

static void ota_from_mqtt(const char *what)
{
    if (!sget("ota_repo")[0] || ota_busy()) return;
    if (!strcmp(what, "check")) { ota_last_check = time(NULL); ota_spawn("check"); return; }
    if (strcmp(what, "install")) return;
    /* only what the last check offered: the same version Home Assistant shows */
    char js[4096] = "", state[24] = "";
    if (slurp(OTA_JSON, js, sizeof js) > 0) ota_field(js, "state", state, sizeof state);
    if (!strcmp(state, "available")) { ota_last_check = time(NULL); ota_spawn("install"); }
}

