/*
 * Weather from Open-Meteo (free, no key): forecast for the location in the settings
 * (wx_lat / wx_lon / wx_name), fetched with curl every 30 min into /data so the page has
 * data right after a reboot. City search goes through Open-Meteo's geocoding API, or the
 * location comes from Home Assistant's own (GET /api/config).
 *   GET /api/weather              -> {"set":1,"name":"..","busy":0,"age":s,"data":{open-meteo json}|null}
 *   GET /api/weather/geo?q=Moscow -> starts a search;  /api/weather/georesult -> {"busy":1} | geocoding json
 *   GET /api/weather/ha           -> {"ok":true,"lat":..,"lon":..,"name":".."} from Home Assistant
 *   GET /api/weather/refresh      -> fetch now
 */
#define WX_FILE "/data/qpam/weather.json"
#define GEO_FILE "/run/qpam/geo.json"
#define WX_EVERY 1800
static pid_t wx_pid, geo_pid;
static time_t wx_try;

static int child_alive(pid_t *p)
{
    if (*p > 0 && kill(*p, 0) == 0) return 1;
    *p = 0;
    return 0;
}
/* curl url -> file, written atomically (file.tmp, then rename) */
static pid_t fetch_spawn(const char *url, const char *file)
{
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int n = open("/dev/null", O_RDWR);
        dup2(n, 0); dup2(n, 1); dup2(n, 2);
        execl("/bin/sh", "sh", "-c", "curl -sf -m 25 -o \"$2.tmp\" \"$1\" && mv -f \"$2.tmp\" \"$2\"",
              "sh", url, file, (char *)NULL);
        _exit(127);
    }
    return p > 0 ? p : 0;
}

static void wx_fetch(void)
{
    if (!sget("wx_lat")[0] || child_alive(&wx_pid)) return;
    char url[700];
    snprintf(url, sizeof url, "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s"
             "&current=temperature_2m,apparent_temperature,relative_humidity_2m,is_day,weather_code,wind_speed_10m"
             "&daily=weather_code,temperature_2m_max,temperature_2m_min,sunrise,sunset,precipitation_probability_max"
             "&timezone=auto&forecast_days=8", sget("wx_lat"), sget("wx_lon"));
    wx_try = time(NULL);
    wx_pid = fetch_spawn(url, WX_FILE);
}

static long wx_age(void)
{
    struct stat st;
    if (stat(WX_FILE, &st)) return -1;
    return (long)(time(NULL) - st.st_mtime);
}

/* 1 Hz: refresh every 30 min, retry a failed fetch every 2 min */
static void wx_tick(void)
{
    if (!sget("wx_lat")[0]) return;
    time_t now = time(NULL);
    if (now < 1700000000) return;                 /* no clock yet */
    long age = wx_age();
    if ((age < 0 || age >= WX_EVERY) && now - wx_try >= 120) wx_fetch();
}
/* location changed: drop the old forecast and fetch the new one */
static void wx_kick(void)
{
    if (child_alive(&wx_pid)) { kill(-wx_pid, SIGTERM); kill(wx_pid, SIGTERM); wx_pid = 0; }
    unlink(WX_FILE); wx_try = 0; wx_fetch();
}

static void bfile(buf_t *b, const char *path, size_t max)
{
    FILE *f = fopen(path, "r");
    if (!f) { bprintf(b, "null"); return; }
    char *d = malloc(max + 1);
    size_t n = d ? fread(d, 1, max, f) : 0;
    fclose(f);
    if (n && (d[0] == '{' || d[0] == '[')) bput(b, d, n); else bprintf(b, "null");
    free(d);
}

static void api_weather(buf_t *b)
{
    char name[400];
    jesc(name, sizeof name, sget("wx_name"));
    bprintf(b, "{\"set\":%d,\"name\":\"%s\",\"busy\":%d,\"age\":%ld,\"data\":", sget("wx_lat")[0] ? 1 : 0, name,
            child_alive(&wx_pid), wx_age());
    if (sget("wx_lat")[0]) bfile(b, WX_FILE, 64 << 10); else bprintf(b, "null");
    bprintf(b, "}");
}

/* a JSON number after "key": (first match) */
static int jnum(const char *js, const char *key, double *v)
{
    char k[64]; const char *p;
    snprintf(k, sizeof k, "\"%s\":", key);
    if (!(p = strstr(js, k))) return 0;
    char *e;
    *v = strtod(p + strlen(k), &e);
    return e != p + strlen(k);
}

static void api_weather_ha(buf_t *b)
{
    char tok[2048], *r = NULL, name[200] = "", en[400];
    double la, lo;
    if (ha_access(tok, sizeof tok)) { bprintf(b, "{\"ok\":false,\"err\":\"Sign in to Home Assistant first\"}"); return; }
    int c = ha_http("GET", "/api/config", NULL, tok, NULL, &r, 65536);
    if (c != 200 || !jnum(r, "latitude", &la) || !jnum(r, "longitude", &lo)) {
        bprintf(b, "{\"ok\":false,\"err\":\"Home Assistant has no location\"}");
        free(r);
        return;
    }
    jfield(r, "location_name", name, sizeof name);
    free(r);
    jesc(en, sizeof en, name[0] ? name : "Home");
    bprintf(b, "{\"ok\":true,\"lat\":%.4f,\"lon\":%.4f,\"name\":\"%s\"}", la, lo, en);
}

static int wx_route(const char *url, const char *q, buf_t *b)
{
    if (strncmp(url, "/api/weather", 12)) return 0;
    const char *c = url + 12;
    if (!*c) api_weather(b);
    else if (!strcmp(c, "/refresh")) { wx_try = 0; wx_fetch(); bprintf(b, "{\"ok\":true}"); }
    else if (!strcmp(c, "/geo")) {
        char name[120], en[400], url2[600];
        if (!qstr(q, "q", name, sizeof name) || !name[0]) { bprintf(b, "{\"ok\":false}"); return 1; }
        urlenc(en, sizeof en, name);
        snprintf(url2, sizeof url2, "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=10&language=en&format=json", en);
        if (child_alive(&geo_pid)) kill(geo_pid, SIGTERM);
        unlink(GEO_FILE);
        geo_pid = fetch_spawn(url2, GEO_FILE);
        bprintf(b, "{\"ok\":true}");
    } else if (!strcmp(c, "/georesult")) {
        if (child_alive(&geo_pid)) bprintf(b, "{\"busy\":1}");
        else { bfile(b, GEO_FILE, 64 << 10); }
    } else if (!strcmp(c, "/ha")) api_weather_ha(b);
    else if (!strcmp(c, "/set")) {                 /* lat, lon and name together, then one fetch */
        char la[40] = "", lo[40] = "", nm[150] = "";
        qstr(q, "lat", la, sizeof la); qstr(q, "lon", lo, sizeof lo); qstr(q, "name", nm, sizeof nm);
        double a = atof(la), o = atof(lo);
        if (la[0] && (a < -90 || a > 90 || o < -180 || o > 180)) { bprintf(b, "{\"ok\":false}"); return 1; }
        if (la[0]) { snprintf(la, sizeof la, "%.4f", a); snprintf(lo, sizeof lo, "%.4f", o); } else lo[0] = nm[0] = 0;
        snprintf(sfind("wx_lat")->val, 160, "%s", la);
        snprintf(sfind("wx_lon")->val, 160, "%s", lo);
        snprintf(sfind("wx_name")->val, 160, "%s", nm);
        settings_save();
        wx_kick();
        bprintf(b, "{\"ok\":true}");
    }
    else bprintf(b, "{\"ok\":false}");
    return 1;
}
