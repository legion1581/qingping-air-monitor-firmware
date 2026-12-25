/*
 * Home Assistant data link (no dashboard): outdoor temperature/humidity from HA sensors.
 *
 * Sign-in: the UI collects user name + password with its own keyboard; airsvc runs HA's
 * login flow and exchanges the authorization code for tokens itself. Only the refresh
 * token is kept (setting ha_token, on /data, never shown by /api/settings); access tokens
 * (30 min) live in /run/qpam/ha.access. The password is not stored.
 *
 *   GET /api/ha/login?user=&pass=      -> {"ok":true} | {"ok":false,"error":"..."}
 *   GET /api/ha/logout                 forget the token
 *   GET /api/ha/status                 -> {"signed":1,"status":"...","user":"..."}
 *   GET /api/ha/sensors?cls=temperature|humidity
 *                                      -> {"ok":true,"list":[{"id","name","v","u"},...]}
 * Outdoor values: a child process polls the two chosen entities every 60 s and writes
 * /run/qpam/outdoor ("<temp °C> <humi %> <unix time>", "-" when missing); /api/now
 * carries them in "out". Plain http only (LAN). Included by airsvc.c after settings.inc.c.
 */
#include <netdb.h>
#include <ctype.h>

#define HA_CLIENT "http://127.0.0.1/"          /* IndieAuth client id (redirect on the same host) */
#define HA_ACCESS "/run/qpam/ha.access"
#define HA_OUT "/run/qpam/outdoor"
#define HA_X "/run/qpam/hatile"      /* extra tile: "<value> <unit> <unix time>" */
#define HA_STATUS "/run/qpam/ha.status"

static int ha_hostport(char *host, size_t hl, int *port)
{
    const char *u = sget("ha_url");
    *port = 8123;
    return hl >= 128 && !strncmp(u, "http://", 7) && sscanf(u + 7, "%127[^:/]:%d", host, port) >= 1;
}

/* one HTTP/1.0 request; body to *out (malloc'd, NUL-terminated); returns the status code or -1 */
static int ha_http(const char *method, const char *path, const char *ctype, const char *auth,
                   const char *body, char **out, size_t cap)
{
    char host[128], p[8], hdr[2600];
    int port, fd, n, code = -1;
    *out = NULL;
    if (!ha_hostport(host, sizeof host, &port)) return -1;
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *ai;
    snprintf(p, sizeof p, "%d", port);
    if (getaddrinfo(host, p, &hints, &ai)) return -1;
    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval tv = { 8, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (fd < 0 || connect(fd, ai->ai_addr, ai->ai_addrlen)) { freeaddrinfo(ai); if (fd >= 0) close(fd); return -1; }
    freeaddrinfo(ai);
    n = snprintf(hdr, sizeof hdr, "%s %s HTTP/1.0\r\nHost: %s:%d\r\nConnection: close\r\n", method, path, host, port);
    if (auth) n += snprintf(hdr + n, sizeof hdr - n, "Authorization: Bearer %s\r\n", auth);
    if (body) n += snprintf(hdr + n, sizeof hdr - n, "Content-Type: %s\r\nContent-Length: %zu\r\n", ctype, strlen(body));
    n += snprintf(hdr + n, sizeof hdr - n, "\r\n");
    send_all(fd, hdr, n);
    if (body) send_all(fd, body, strlen(body));
    size_t got = 0, sz = 16384;
    char *r = malloc(sz);
    while (r && (n = read(fd, r + got, sz - 1 - got)) > 0) {
        got += n;
        if (got + 1 >= sz) {
            if (sz >= cap) break;
            char *t = realloc(r, sz * 2);
            if (!t) break;
            r = t; sz *= 2;
        }
    }
    close(fd);
    if (!r) return -1;
    r[got] = 0;
    sscanf(r, "HTTP/%*s %d", &code);
    char *bd = strstr(r, "\r\n\r\n");
    if (bd) memmove(r, bd + 4, strlen(bd + 4) + 1);
    else r[0] = 0;
    *out = r;
    return code;
}

/* "key":"value" (first occurrence) from JSON text, unescaping \" \\ \/ and \uXXXX (BMP) */
static int jfield(const char *js, const char *key, char *out, size_t len)
{
    char k[64]; const char *p; size_t o = 0;
    snprintf(k, sizeof k, "\"%s\":", key);
    if (!(p = strstr(js, k))) return 0;
    p += strlen(k);
    while (*p == ' ') p++;
    if (*p != '"') return 0;
    for (p++; *p && *p != '"' && o + 4 < len; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'u' && p[1] && p[2] && p[3] && p[4]) {
                char h[5] = {p[1], p[2], p[3], p[4], 0};
                unsigned c = (unsigned)strtoul(h, NULL, 16);
                p += 4;
                if (c < 0x80) out[o++] = (char)c;
                else if (c < 0x800) { out[o++] = 0xc0 | c >> 6; out[o++] = 0x80 | (c & 63); }
                else { out[o++] = 0xe0 | c >> 12; out[o++] = 0x80 | (c >> 6 & 63); out[o++] = 0x80 | (c & 63); }
                continue;
            }
            out[o++] = *p == 'n' ? ' ' : *p;
            continue;
        }
        out[o++] = *p;
    }
    out[o] = 0;
    return 1;
}

static void jesc(char *out, size_t len, const char *s)   /* JSON string body */
{
    size_t o = 0;
    for (; *s && o + 7 < len; s++) {
        if (*s == '"' || *s == '\\') { out[o++] = '\\'; out[o++] = *s; }
        else if ((unsigned char)*s < 0x20) o += snprintf(out + o, len - o, "\\u%04x", *s);
        else out[o++] = *s;
    }
    out[o] = 0;
}

static void urlenc(char *out, size_t len, const char *s)
{
    size_t o = 0;
    for (; *s && o + 4 < len; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out[o++] = c;
        else o += snprintf(out + o, len - o, "%%%02X", c);
    }
    out[o] = 0;
}

static void ha_status_set(const char *s)
{
    mkdir("/run/qpam", 0755);
    FILE *f = fopen(HA_STATUS, "w");
    if (f) { fprintf(f, "%s\n", s); fclose(f); }
}

static void ha_access_save(const char *tok)
{
    mkdir("/run/qpam", 0755);
    FILE *f = fopen(HA_ACCESS ".tmp", "w");
    if (!f) return;
    fchmod(fileno(f), 0600);
    fprintf(f, "%ld %s\n", (long)time(NULL) + 1500, tok);
    fclose(f);
    rename(HA_ACCESS ".tmp", HA_ACCESS);
}

/* a valid access token into tok (refreshing it when needed); 0 ok, -1 failed */
static int ha_access(char *tok, size_t len)
{
    FILE *f = fopen(HA_ACCESS, "r");
    if (f) {
        char line[2200];
        long exp = 0;
        int ok = fgets(line, sizeof line, f) && sscanf(line, "%ld %2047s", &exp, tok) == 2 && exp > time(NULL) + 60;
        fclose(f);
        if (ok) return 0;
    }
    const char *rt = sget("ha_token");
    if (!rt[0]) { ha_status_set("Not signed in"); return -1; }
    char body[1200], ert[600], *r;
    urlenc(ert, sizeof ert, rt);
    snprintf(body, sizeof body, "grant_type=refresh_token&client_id=%s&refresh_token=%s", HA_CLIENT, ert);
    int code = ha_http("POST", "/auth/token", "application/x-www-form-urlencoded", NULL, body, &r, 65536);
    if (code != 200 || !jfield(r, "access_token", tok, len)) {
        ha_status_set(code < 0 ? "Home Assistant not reachable" :
                      code == 400 ? "Sign-in expired: sign in again" : "Home Assistant refused the token");
        free(r);
        return -1;
    }
    free(r);
    ha_access_save(tok);
    return 0;
}

static void api_ha_login(buf_t *b, const char *q)
{
    char user[128], pass[128], body[1024], *r = NULL, flow[128], code[128], eu[300], ep[300], err[128] = "";
    char host[128];
    int port;
    qstr(q, "user", user, sizeof user);
    qstr(q, "pass", pass, sizeof pass);
    if (!ha_hostport(host, sizeof host, &port)) { BLIT(b, "{\"ok\":false,\"error\":\"Use an http:// address\"}"); return; }
    snprintf(body, sizeof body, "{\"client_id\":\"%s\",\"handler\":[\"homeassistant\",null],"
             "\"redirect_uri\":\"%s\"}", HA_CLIENT, HA_CLIENT);
    int c = ha_http("POST", "/auth/login_flow", "application/json", NULL, body, &r, 65536);
    if (c < 0) snprintf(err, sizeof err, "Server not reachable");
    else if (!jfield(r, "flow_id", flow, sizeof flow)) snprintf(err, sizeof err, "Unexpected reply from the server");
    free(r); r = NULL;
    if (!err[0]) {
        char path[200];
        jesc(eu, sizeof eu, user); jesc(ep, sizeof ep, pass);
        snprintf(body, sizeof body, "{\"username\":\"%s\",\"password\":\"%s\",\"client_id\":\"%s\"}", eu, ep, HA_CLIENT);
        snprintf(path, sizeof path, "/auth/login_flow/%s", flow);
        c = ha_http("POST", path, "application/json", NULL, body, &r, 65536);
        if (c < 0) snprintf(err, sizeof err, "Server not reachable");
        else if (!strstr(r, "\"create_entry\"") || !jfield(r, "result", code, sizeof code))
            snprintf(err, sizeof err, strstr(r, "invalid_auth") ? "Wrong username or password" :
                     strstr(r, "\"step_id\":\"mfa\"") ? "Two-factor login is not supported here" : "Sign-in refused");
        free(r); r = NULL;
    }
    memset(pass, 0, sizeof pass); memset(ep, 0, sizeof ep); memset(body, 0, sizeof body);
    if (!err[0]) {
        char tok[2100], rt[600];
        snprintf(body, sizeof body, "grant_type=authorization_code&client_id=%s&code=%s", HA_CLIENT, code);
        c = ha_http("POST", "/auth/token", "application/x-www-form-urlencoded", NULL, body, &r, 65536);
        if (c != 200 || !jfield(r, "access_token", tok, sizeof tok) || !jfield(r, "refresh_token", rt, sizeof rt) ||
            strlen(rt) >= sizeof S[0].val)
            snprintf(err, sizeof err, "Could not get a token");
        else {
            snprintf(sfind("ha_token")->val, sizeof S[0].val, "%s", rt);
            snprintf(sfind("ha_user")->val, sizeof S[0].val, "%s", user);
            settings_save();
            ha_access_save(tok);
            ha_status_set("Signed in");
        }
        free(r);
    }
    if (err[0]) { bprintf(b, "{\"ok\":false,\"error\":\"%s\"}", err); return; }
    BLIT(b, "{\"ok\":true}");
}

static void ha_logout(void)
{
    sfind("ha_token")->val[0] = 0;
    sfind("ha_user")->val[0] = 0;
    settings_save();
    unlink(HA_ACCESS); unlink(HA_OUT); unlink(HA_X);
    ha_status_set("Not signed in");
}

static void api_ha_status(buf_t *b)
{
    char st[160] = "";
    FILE *f = fopen(HA_STATUS, "r");
    if (f && fgets(st, sizeof st, f)) st[strcspn(st, "\n")] = 0;
    if (f) fclose(f);
    if (!st[0]) snprintf(st, sizeof st, "%s", sget("ha_token")[0] ? "Signed in" : "Not signed in");
    bprintf(b, "{\"signed\":%d,\"status\":", sget("ha_token")[0] != 0);
    bstr(b, st);
    BLIT(b, ",\"user\":");
    bstr(b, sget("ha_user"));
    BLIT(b, "}");
}

/* the objects of a JSON array, one at a time: [start, *end) of each top-level {...} */
static const char *jnext_obj(const char *p, const char **end)
{
    while (*p && *p != '{') p++;
    if (!*p) return NULL;
    int depth = 0, str = 0;
    for (const char *s = p; *s; s++) {
        if (str) { if (*s == '\\' && s[1]) s++; else if (*s == '"') str = 0; continue; }
        if (*s == '"') str = 1;
        else if (*s == '{') depth++;
        else if (*s == '}' && --depth == 0) { *end = s + 1; return p; }
    }
    return NULL;
}

static void api_ha_sensors(buf_t *b, const char *q)
{
    char cls[24], tok[2100], *r = NULL;
    qstr(q, "cls", cls, sizeof cls);
    if (ha_access(tok, sizeof tok)) { BLIT(b, "{\"ok\":false,\"error\":\"Not signed in to Home Assistant\"}"); return; }
    int c = ha_http("GET", "/api/states", NULL, tok, NULL, &r, 8 << 20);
    if (c != 200 || !r) { free(r); bprintf(b, "{\"ok\":false,\"error\":\"Home Assistant answered %d\"}", c); return; }
    BLIT(b, "{\"ok\":true,\"list\":[");
    int n = 0;
    const char *e = NULL, *o = r;
    while ((o = jnext_obj(o, &e))) {
        char *obj = strndup(o, e - o), id[160], dc[40] = "", name[160] = "", st[40] = "", un[16] = "";
        o = e;
        if (!obj) break;
        if (jfield(obj, "entity_id", id, sizeof id) && !strncmp(id, "sensor.", 7)) {
            jfield(obj, "device_class", dc, sizeof dc);
            jfield(obj, "unit_of_measurement", un, sizeof un);
            int want = !strcmp(cls, "temperature") ? (!strcmp(dc, "temperature") || !strcmp(un, "°C") || !strcmp(un, "°F"))
                     : !strcmp(cls, "humidity") ? (!strcmp(dc, "humidity") || (!dc[0] && !strcmp(un, "%")))
                     : !strcmp(cls, "pressure") ? (!strcmp(dc, "pressure") || !strcmp(dc, "atmospheric_pressure") ||
                                                   (!dc[0] && x_unit_ok(un))) : 0;
            /* skip our own entities (they would show the indoor value); HA writes - as _ */
            char me[80];
            snprintf(me, sizeof me, "%s", sget("name"));
            for (char *m = me; *m; m++) if (*m == '-') *m = '_';
            if (want && me[0] && strstr(id, me)) want = 0;
            if (want) {
                jfield(obj, "friendly_name", name, sizeof name);
                jfield(obj, "state", st, sizeof st);
                bprintf(b, "%s{\"id\":", n++ ? "," : "");
                bstr(b, id); BLIT(b, ",\"name\":"); bstr(b, name[0] ? name : id);
                BLIT(b, ",\"v\":"); bstr(b, st); BLIT(b, ",\"u\":"); bstr(b, un); BLIT(b, "}");
            }
        }
        free(obj);
    }
    free(r);
    BLIT(b, "]}");
}

/* child: read the chosen entities, write HA_OUT (outdoor, °C / %) and HA_X (extra tile, HA's own unit) */
static int ha_outdoor_once(void)
{
    char tok[2100], path[220], st[40], un[16], xu[16] = "-", *r;
    float t = NAN, h = NAN, x = NAN;
    if (ha_access(tok, sizeof tok)) return 1;
    for (int k = 0; k < 3; k++) {
        const char *id = sget(k == 2 ? "x_ent" : k ? "out_humi" : "out_temp");
        if (k < 2 && !sint("out_on")) continue;
        if (!id[0] || strpbrk(id, " /?&#%")) continue;
        snprintf(path, sizeof path, "/api/states/%s", id);
        int c = ha_http("GET", path, NULL, tok, NULL, &r, 65536);
        if (c == 200 && r && jfield(r, "state", st, sizeof st)) {
            char *endp;
            float v = strtof(st, &endp);
            if (endp != st && isfinite(v)) {
                un[0] = 0;
                jfield(r, "unit_of_measurement", un, sizeof un);
                if (!k) t = !strcmp(un, "°F") ? (v - 32) / 1.8f : v;
                else if (k == 1) h = v;
                else { x = v; if (un[0] && !strchr(un, ' ')) snprintf(xu, sizeof xu, "%s", un); }
            }
        }
        if (c < 0) ha_status_set("Home Assistant not reachable");
        else if (c == 401) unlink(HA_ACCESS);
        else if (c == 200) ha_status_set("Signed in");
        free(r);
    }
    FILE *f = fopen(HA_OUT ".tmp", "w");
    if (!f) return 1;
    if (isnan(t)) fprintf(f, "- "); else fprintf(f, "%.2f ", t);
    if (isnan(h)) fprintf(f, "- "); else fprintf(f, "%.1f ", h);
    fprintf(f, "%ld\n", (long)time(NULL));
    fclose(f);
    rename(HA_OUT ".tmp", HA_OUT);
    if (sget("x_ent")[0] && (f = fopen(HA_X ".tmp", "w"))) {
        if (isnan(x)) fprintf(f, "- "); else fprintf(f, "%.4f ", x);
        fprintf(f, "%s %ld\n", xu, (long)time(NULL));
        fclose(f);
        rename(HA_X ".tmp", HA_X);
    }
    return 0;
}
/* the extra tile's pressure into the snapshot (hPa), so it is recorded like a sensor of ours */
static void ha_x_reading(air_snapshot_t *o)
{
    char vs[24], us[16];
    long when = 0;
    int ok = 0;
    float v = 0;
    FILE *f = sget("ha_token")[0] && sget("x_ent")[0] ? fopen(HA_X, "r") : NULL;
    if (f) {
        if (fscanf(f, "%23s %15s %ld", vs, us, &when) == 3) {
            if (x_unit_ok(us) && strcmp(us, g_xunit)) {      /* remembered, so the UI has it at boot */
                snprintf(g_xunit, sizeof g_xunit, "%s", us);
                setting_t *s = sfind("x_unit");
                if (s) { snprintf(s->val, sizeof s->val, "%s", us); settings_save(); }
            }
            if (strcmp(vs, "-") && time(NULL) - when < 900 && x_unit_ok(us)) { v = strtof(vs, NULL) * x_unit_hpa(us); ok = 1; }
        }
        fclose(f);
    }
    air_set_reading(o, AIR_PRESS, v, ok);
}
/* the outdoor readings into the snapshot, so they are recorded too (only while Outdoor is on) */
static void ha_out_reading(air_snapshot_t *o)
{
    char ts[16], hs[16];
    long when = 0;
    int okt = 0, okh = 0;
    float t = 0, h = 0;
    FILE *f = sint("out_on") && sget("ha_token")[0] ? fopen(HA_OUT, "r") : NULL;
    if (f) {
        if (fscanf(f, "%15s %15s %ld", ts, hs, &when) == 3 && time(NULL) - when < 900) {
            if (sget("out_temp")[0] && strcmp(ts, "-")) { t = strtof(ts, NULL); okt = 1; }
            if (sget("out_humi")[0] && strcmp(hs, "-")) { h = strtof(hs, NULL); okh = 1; }
        }
        fclose(f);
    }
    air_set_reading(o, AIR_OTEMP, t, okt);
    air_set_reading(o, AIR_OHUMI, h, okh);
}
static void ha_readings(air_snapshot_t *o) { ha_x_reading(o); ha_out_reading(o); }

/* "2026-12-13T06:00:00.123+00:00" -> unix time */
static time_t ha_iso_time(const char *s)
{
    struct tm tm = {0};
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6)
        return 0;
    tm.tm_year -= 1900; tm.tm_mon -= 1;
    time_t t = timegm(&tm);
    const char *z = s + 19;
    while (*z && *z != '+' && *z != '-' && *z != 'Z') z++;
    int oh = 0, om = 0;
    if ((*z == '+' || *z == '-') && sscanf(z + 1, "%d:%d", &oh, &om) >= 1) t -= (*z == '-' ? -1 : 1) * (oh * 3600 + om * 60);
    return t;
}

/* History of the Home Assistant sensors we record (pressure, outdoor temperature and humidity):
 * on a new sensor, import its past 10 days from Home Assistant's recorder (5-minute means,
 * gaps under 3 h held at the last value). Done once per sensor; the sensor each recorded
 * history belongs to is kept in its .src file. */
#define XH_DAYS 10
#define XH_MAX (XH_DAYS * 288 + 8)
static const struct { air_sensor_t s; const char *key, *src, *what; int need_out; } HA_HIST[] = {
    {AIR_PRESS, "x_ent", "/data/qpam/press.src", "pressure", 0},
    {AIR_OTEMP, "out_temp", "/data/qpam/otemp.src", "outdoor temperature", 1},
    {AIR_OHUMI, "out_humi", "/data/qpam/ohumi.src", "outdoor humidity", 1},
};
#define HA_NHIST ((int)(sizeof HA_HIST / sizeof HA_HIST[0]))
static int ha_hist_import_once(int k, const char *id)
{
    char tok[2100], path[512], st[40], un[16] = "", ts[48], *r = NULL;
    air_sensor_t sen = HA_HIST[k].s;
    if (ha_access(tok, sizeof tok)) return 1;
    snprintf(path, sizeof path, "/api/states/%s", id);
    if (ha_http("GET", path, NULL, tok, NULL, &r, 65536) != 200 || !r) { free(r); return 1; }
    jfield(r, "unit_of_measurement", un, sizeof un);
    free(r); r = NULL;
    float f = 1, off = 0;                            /* stored value = HA value * f + off */
    if (sen == AIR_PRESS) { if (!x_unit_ok(un)) return 1; f = x_unit_hpa(un); }
    else if (sen == AIR_OTEMP && !strcmp(un, "°F")) { f = 1 / 1.8f; off = -32 / 1.8f; }
    time_t now = time(NULL), t0 = now - XH_DAYS * 86400;
    struct tm g;
    gmtime_r(&t0, &g);
    char from[32], to[32];
    strftime(from, sizeof from, "%Y-%m-%dT%H:%M:%SZ", &g);
    gmtime_r(&now, &g);
    strftime(to, sizeof to, "%Y-%m-%dT%H:%M:%SZ", &g);       /* without it HA returns only one day */
    snprintf(path, sizeof path, "/api/history/period/%s?filter_entity_id=%s&end_time=%s&minimal_response&no_attributes",
             from, id, to);
    if (ha_http("GET", path, NULL, tok, NULL, &r, 16 << 20) != 200 || !r) { free(r); return 1; }
    static time_t slot_t[XH_MAX];
    static float slot_v[XH_MAX];
    static double sum[XH_MAX];
    static int cnt[XH_MAX], bad[XH_MAX];
    time_t base = t0 - t0 % 300, cur = now - now % 300;
    int ns = (int)((cur - base) / 300);
    if (ns > XH_MAX) ns = XH_MAX;
    memset(sum, 0, sizeof sum); memset(cnt, 0, sizeof cnt); memset(bad, 0, sizeof bad);
    const char *e = NULL, *o = r;
    float last = NAN;
    time_t last_t = 0;
    int first = -1;
    while ((o = jnext_obj(o, &e))) {
        char *obj = strndup(o, e - o);
        o = e;
        if (!obj) break;
        if (jfield(obj, "state", st, sizeof st) && jfield(obj, "last_changed", ts, sizeof ts)) {
            time_t t = ha_iso_time(ts);
            int i = t < base ? 0 : (int)((t - base) / 300);   /* the state before the window counts from its start */
            char *endp;
            float v = strtof(st, &endp);
            if (i < ns) {
                if (endp != st && isfinite(v)) { sum[i] += v * f + off; cnt[i]++; if (first < 0 || i < first) first = i; }
                else bad[i] = 1;
            }
        }
        free(obj);
    }
    free(r);
    int n = 0;
    for (int i = first < 0 ? ns : first; i < ns; i++) {
        time_t t = base + (time_t)i * 300;
        if (cnt[i]) { last = (float)(sum[i] / cnt[i]); last_t = t; }
        else if (bad[i]) last = NAN;
        if (isnan(last) || t - last_t > 3 * 3600) continue;
        slot_t[n] = t; slot_v[n] = cnt[i] ? (float)(sum[i] / cnt[i]) : last; n++;
    }
    int w = air_replace_history(sen, slot_t, slot_v, n);
    if (w < 0) return 1;
    char tmp[64];
    snprintf(tmp, sizeof tmp, "%s.tmp", HA_HIST[k].src);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return 1;
    fprintf(fp, "%s\n", id);
    fclose(fp);
    rename(tmp, HA_HIST[k].src);
    fprintf(stderr, "airsvc: %s history: %d values from Home Assistant (%s)\n", HA_HIST[k].what, w, id);
    return 0;
}
static time_t ha_hist_last[HA_NHIST];
static pid_t ha_hist_pid;
static void ha_hist_import_tick(int force)
{
    if (force) memset(ha_hist_last, 0, sizeof ha_hist_last);
    if (!sget("ha_token")[0]) return;
    if (ha_hist_pid > 0 && kill(ha_hist_pid, 0) == 0) return;   /* one import at a time */
    ha_hist_pid = 0;
    time_t now = time(NULL);
    for (int k = 0; k < HA_NHIST; k++) {
        const char *id = sget(HA_HIST[k].key);
        if (!id[0] || strpbrk(id, " /?&#%") || (HA_HIST[k].need_out && !sint("out_on"))) continue;
        char src[200] = "";
        FILE *f = fopen(HA_HIST[k].src, "r");
        if (f) { if (!fgets(src, sizeof src, f)) src[0] = 0; fclose(f); }
        src[strcspn(src, "\n")] = 0;
        if (!strcmp(src, id)) continue;              /* history already belongs to this sensor */
        if (now - ha_hist_last[k] < 600) continue;   /* one try every 10 minutes */
        ha_hist_last[k] = now;
        pid_t p = fork();
        if (!p) { alarm(240); _exit(ha_hist_import_once(k, id)); }
        if (p > 0) ha_hist_pid = p;
        return;
    }
}

static time_t ha_out_last;
static void ha_tick(int force)
{
    ha_hist_import_tick(force);
    if (!sget("ha_token")[0]) return;
    if (!(sint("out_on") && (sget("out_temp")[0] || sget("out_humi")[0])) && !sget("x_ent")[0]) return;
    time_t now = time(NULL);
    if (!force && now - ha_out_last < 60) return;
    ha_out_last = now;
    mkdir("/run/qpam", 0755);
    if (!fork()) { alarm(30); _exit(ha_outdoor_once()); }
}
/* "out" for /api/now: {"ht":1,"hh":1,"t":"9.4","tu":"°C","h":"78"} ("--" when stale or missing) */
static void ha_out_json(buf_t *b)
{
    int on = sint("out_on") && sget("ha_token")[0];
    char ts[16] = "", hs[16] = "";
    float t = NAN, h = NAN;
    long when = 0;
    if (on) {
        FILE *f = fopen(HA_OUT, "r");
        if (f) {
            if (fscanf(f, "%15s %15s %ld", ts, hs, &when) == 3 && time(NULL) - when < 900) {
                if (strcmp(ts, "-")) t = strtof(ts, NULL);
                if (strcmp(hs, "-")) h = strtof(hs, NULL);
            }
            fclose(f);
        }
    }
    char tt[24] = "--", ht[24] = "--";
    if (!isnan(t)) cv_format(AIR_TEMP, t, 1, tt, sizeof tt);
    if (!isnan(h)) snprintf(ht, sizeof ht, "%.0f", h);
    bprintf(b, ",\"out\":{\"ht\":%d,\"hh\":%d,\"t\":", on && sget("out_temp")[0], on && sget("out_humi")[0]);
    bstr(b, tt);
    BLIT(b, ",\"tu\":"); bstr(b, cv_unit(AIR_TEMP, "°C"));
    BLIT(b, ",\"h\":"); bstr(b, ht);
    BLIT(b, "}");

    /* "x": the extra tile, {"on":1,"slot":3,"t":"1013","u":"hPa"} ("--" when stale or missing) */
    int slot = sint("x_slot"), xon = sget("ha_token")[0] && sget("x_ent")[0] && slot >= AIR_CO2 && slot <= AIR_TVOC;
    char xs[24] = "", xu[16] = "", xt[24] = "--";
    long xw = 0;
    FILE *f = xon ? fopen(HA_X, "r") : NULL;
    if (f) {
        if (fscanf(f, "%23s %15s %ld", xs, xu, &xw) == 3 && time(NULL) - xw < 900 && strcmp(xs, "-")) {
            int dp = x_unit_dp(xu);
            snprintf(xt, sizeof xt, "%.*f", dp < 0 ? 1 : dp, strtof(xs, NULL));
        }
        fclose(f);
    }
    if (!strcmp(xu, "-")) xu[0] = 0;
    bprintf(b, ",\"x\":{\"on\":%d,\"slot\":%d,\"t\":", xon, slot);
    bstr(b, xt);
    BLIT(b, ",\"u\":"); bstr(b, xu);
    BLIT(b, "}");
}

/* a new server address: the old token belongs to the old server */
static void ha_logout_quiet(void) { if (sget("ha_token")[0]) ha_logout(); }
static void ha_kick(void) { unlink(HA_OUT); unlink(HA_X); ha_out_last = 0; ha_tick(1); }

static int ha_route(const char *url, const char *q, buf_t *b)
{
    if (!strcmp(url, "/api/ha/login")) { api_ha_login(b, q); ha_out_last = 0; ha_tick(1); }
    else if (!strcmp(url, "/api/ha/logout")) { ha_logout(); BLIT(b, "{\"ok\":true}"); }
    else if (!strcmp(url, "/api/ha/status")) api_ha_status(b);
    else if (!strcmp(url, "/api/ha/sensors")) api_ha_sensors(b, q);
    else return 0;
    return 1;
}
