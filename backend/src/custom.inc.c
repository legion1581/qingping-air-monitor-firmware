/*
 * Your own interface and back end. Included by airsvc.c.
 *
 * /data/custom/custom.conf picks them (UI=<folder>, BACKEND=<binary>); /opt/qpam/run-air.sh
 * reads it when the back end starts, passes the interface folder to airsvc and writes what it
 * chose to /run/qpam/custom.state. qpam-custom switches the file on and off and restarts
 * (custom.conf <-> custom.conf.off); five presses of the top button do "qpam-custom off".
 *
 *   GET /api/custom/status   -> {"conf":"on|off|none","ui":"..","ui_custom":..,"backend":"..",
 *                                "backend_custom":..,"ui_conf":"..","backend_conf":"..","note":".."}
 *   GET /api/custom/set?on=0|1   qpam-custom off|on (restarts the back end and the interface)
 *   GET /api/custom/persist?on=0|1   keep system changes (PERSIST=1), from the next start on;
 *                                status: "persist":running,"persist_next":..,"persist_note":".."
 *   GET /api/custom/apply        qpam-custom apply (picks up changed files)
 */
#define CUSTOM_CONF  "/data/custom/custom.conf"
#define CUSTOM_STATE "/run/qpam/custom.state"
#define BUILTIN_UI   "/opt/qpam/web"
#define BUILTIN_AIR  "/opt/qpam/airsvc"

/* value of KEY= in the state file */
static void custom_state(const char *key, char *out, size_t len)
{
    out[0] = 0;
    FILE *f = fopen(CUSTOM_STATE, "r");
    char line[600];
    size_t kl = strlen(key);
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!strncmp(line, key, kl) && line[kl] == '=') snprintf(out, len, "%s", line + kl + 1);
    }
    if (f) fclose(f);
}

static void custom_run(const char *cmd)
{
    /* qpam-custom restarts this service: run it as its own transient unit, so it is not
       stopped with us halfway through, and a second after the answer has gone out */
    const char *argv[] = { "/usr/bin/systemd-run", "--quiet", "--collect", "--on-active=1",
                           "/usr/local/sbin/qpam-custom", cmd, NULL };
    spawn(argv);
}

static int custom_route(const char *url, const char *q, buf_t *b)
{
    if (!strcmp(url, "/api/custom/set")) {
        int on = qint(q, "on", -1);
        if (on == 0 || on == 1) custom_run(on ? "on" : "off");
    } else if (!strcmp(url, "/api/custom/persist")) {
        int on = qint(q, "on", -1);
        char o[256];
        const char *a[] = {"/usr/local/sbin/qpam-custom", "persist", on ? "on" : "off", NULL};
        if (on == 0 || on == 1) capture(a, o, sizeof o);
    } else if (!strcmp(url, "/api/custom/apply")) {
        custom_run("apply");
    } else if (strcmp(url, "/api/custom/status")) {
        return 0;
    }
    char exe[256] = "";
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[n > 0 ? n : 0] = 0;
    char uc[256], bc[256], note[512];
    custom_state("UI_CONF", uc, sizeof uc);
    custom_state("BACKEND_CONF", bc, sizeof bc);
    custom_state("NOTE", note, sizeof note);
    const char *conf = access(CUSTOM_CONF, F_OK) == 0 ? "on" : access(CUSTOM_CONF ".off", F_OK) == 0 ? "off" : "none";
    bprintf(b, "{\"conf\":\"%s\",\"ui\":", conf);
    bstr(b, root);
    bprintf(b, ",\"ui_custom\":%d,\"backend\":", strcmp(root, BUILTIN_UI) != 0);
    bstr(b, exe);
    bprintf(b, ",\"backend_custom\":%d,\"ui_conf\":", exe[0] && strcmp(exe, BUILTIN_AIR) != 0);
    bstr(b, uc);
    bprintf(b, ",\"backend_conf\":");
    bstr(b, bc);
    bprintf(b, ",\"note\":");
    bstr(b, note);
    /* PERSIST=1|yes|on|true, as the boot (board/flash/init) reads it */
    int next = 0;
    char line[600], why[256] = "";
    FILE *f = fopen(CUSTOM_CONF, "r");
    while (f && fgets(line, sizeof line, f))
        if (!strncasecmp(line, "PERSIST=", 8)) {
            line[8 + strcspn(line + 8, " \t\r\n")] = 0;
            next = !strcmp(line + 8, "1") || !strcasecmp(line + 8, "yes") || !strcasecmp(line + 8, "on") || !strcasecmp(line + 8, "true");
        }
    if (f) fclose(f);
    if ((f = fopen("/data/root/off-reason", "r"))) { if (!fgets(why, sizeof why, f)) why[0] = 0; fclose(f); }
    why[strcspn(why, "\n")] = 0;
    bprintf(b, ",\"persist\":%d,\"persist_next\":%d,\"persist_note\":", access("/run/qpam-persist", F_OK) == 0, next);
    bstr(b, why);
    bprintf(b, "}");
    return 1;
}
