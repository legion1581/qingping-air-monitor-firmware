/*
 * homekit.inc.c: airsvc's side of HomeKit. The accessory is a program of its own (cog/homekit,
 * qpam-homekit.service); it reads /api/homekit/values. Settings -> HomeKit uses the rest.
 *   GET /api/homekit            {on, run: status of the accessory with setup code and QR text, or null}
 *   GET /api/homekit/values     readings in HomeKit's units, null while a sensor has none
 *   GET /api/homekit/identify   "which one is it?" from the Home app: a message and the chime
 *   GET /api/homekit/reset      forget all pairings, new identity and setup code
 */
#define HK_STATE "/data/qpam/homekit.state"
static void homekit_apply(int boot)
{
    int on = sint("homekit");
    if (boot && !on) return;
    mkdir("/run/qpam", 0755);
    FILE *f = fopen("/run/qpam/homekit.name", "w");
    if (f) { fprintf(f, "%s%sAir Monitor 2\n", sget("mqtt_room"), *sget("mqtt_room") ? " " : ""); fclose(f); }
    const char *a[] = {"/usr/bin/systemctl", !on ? "stop" : boot ? "start" : "restart", "--no-block", "qpam-homekit.service", NULL};
    spawn(a);
}
static void hk_num(buf_t *b, const char *key, int ok, double v, const char *fmt)
{
    char t[32]; snprintf(t, sizeof t, fmt, v);
    bprintf(b, ",\"%s\":%s", key, ok ? t : "null");
}
static void homekit_values(buf_t *b)
{
    static const struct { int s; const char *k, *f; } R[] = {
        {AIR_TEMP, "t", "%.1f"}, {AIR_HUMI, "h", "%.0f"}, {AIR_CO2, "co2", "%.0f"}, {AIR_PM25, "pm25", "%.0f"}, {AIR_PM10, "pm10", "%.0f"} };
    static const int Q[] = {AIR_PM25, AIR_PM10, AIR_TVOC};
    int aq = 0;     /* HomeKit: 1 excellent ... 5 poor; the worst of the three, by the levels shown on screen */
    for (int i = 0; i < 3; i++) if (snap.r[Q[i]].valid) {
        int l = air_level((air_sensor_t)Q[i], snap.r[Q[i]].value) + 1;
        if (l > 5) l = 5;
        if (l > aq) aq = l;
    }
    bprintf(b, "{\"ok\":1");
    for (unsigned i = 0; i < sizeof R / sizeof R[0]; i++) hk_num(b, R[i].k, snap.r[R[i].s].valid, snap.r[R[i].s].value, R[i].f);
    /* eTVOC is an index: back through its curve to the µg/m³ it stands for (see qp_etvoc) */
    double e = snap.r[AIR_TVOC].value, ug = (log(501.0 - (e > 500 ? 500 : e)) - 6.24) * -2215.4;
    hk_num(b, "voc", snap.r[AIR_TVOC].valid, ug < 0 ? 0 : ug > 1000 ? 1000 : ug, "%.0f");
    hk_num(b, "aq", aq > 0, aq, "%.0f");
    hk_num(b, "lux", snap.lux >= 0, snap.lux, "%.1f");
    hk_num(b, "batt", snap.battery >= 0, snap.battery, "%.0f");
    hk_num(b, "chg", snap.battery >= 0, snap.charging ? 1 : 0, "%.0f");
    bput(b, "}", 1);
}
static int homekit_route(const char *url, buf_t *b)
{
    if (!strcmp(url, "/api/homekit/values")) homekit_values(b);
    else if (!strcmp(url, "/api/homekit")) {
        char s[512] = "";
        FILE *f = sint("homekit") ? fopen("/run/qpam/homekit.json", "r") : NULL;
        if (f) { if (!fgets(s, sizeof s, f)) s[0] = 0; fclose(f); }
        s[strcspn(s, "\n")] = 0;
        bprintf(b, "{\"on\":%d,\"run\":%s}", sint("homekit"), s[0] == '{' ? s : "null");
    } else if (!strcmp(url, "/api/homekit/identify")) {
        show_message("This is the monitor the Home app is asking for");
        bprintf(b, "{\"ok\":true}");
    } else if (!strcmp(url, "/api/homekit/reset")) {
        const char *a[] = {"/usr/bin/systemctl", "kill", "-s", "USR1", "qpam-homekit.service", NULL};
        if (sint("homekit")) spawn(a); else unlink(HK_STATE);
        bprintf(b, "{\"ok\":true}");
    } else return 0;
    return 1;
}
