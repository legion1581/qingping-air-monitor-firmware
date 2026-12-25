/*
 * Wi-Fi settings for the UI (Debian): talks to wpa_supplicant's control socket
 * (/run/wpa_supplicant/wlan0, qpam-wifi.service) directly, so SSIDs and passwords
 * never pass through a shell. Saved networks persist through
 * "qpam-bootctl wifi-save" (raw, checksummed, in misc), loaded again at boot.
 * Included by airsvc.c (uses its buf_t helpers).
 *
 *   GET /api/wifi/status                 state, ssid, ip, rssi, available
 *   GET /api/wifi/scan[?go=1]            networks (go=1 starts a new scan first)
 *   GET /api/wifi/connect?ssid=&psk=&sae= add/replace the network and select it
 *   GET /api/wifi/save                   connection worked: keep it (all networks on)
 *   GET /api/wifi/forget?ssid=           remove a saved network
 *   GET /api/wifi/power?on=0|1           disconnect / reconnect
 */
#include <sys/un.h>
#include <sys/wait.h>

#define BLIT(b, lit) bput(b, lit, sizeof(lit) - 1)   /* string literal, exact length */
#define WPA_CTRL  "/run/wpa_supplicant/wlan0"
#define WPA_LOCAL "/run/airsvc-wpa.sock"
#define WPA_CONF  "/run/qpam/wpa.conf"

static int wpa_req(const char *cmd, char *reply, size_t len)
{
    struct sockaddr_un l = { .sun_family = AF_UNIX }, r = { .sun_family = AF_UNIX };
    struct timeval tv = { 4, 0 };
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    ssize_t n = -1;

    if (fd < 0) return -1;
    strcpy(l.sun_path, WPA_LOCAL);
    strcpy(r.sun_path, WPA_CTRL);
    unlink(WPA_LOCAL);
    if (bind(fd, (struct sockaddr *)&l, sizeof l) == 0 &&
        connect(fd, (struct sockaddr *)&r, sizeof r) == 0 &&
        send(fd, cmd, strlen(cmd), 0) >= 0) {
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        /* skip unsolicited event messages ("<3>...") */
        do { n = recv(fd, reply, len - 1, 0); } while (n > 0 && reply[0] == '<');
    }
    close(fd);
    unlink(WPA_LOCAL);
    if (n < 0) return -1;
    reply[n] = 0;
    return (int)n;
}

static int wpa_ok(const char *cmd)
{
    char r[64];
    return wpa_req(cmd, r, sizeof r) > 0 && !strncmp(r, "OK", 2);
}

/* query value, URL-decoded ('+' = space) */
static int qstr(const char *q, const char *key, char *out, size_t len)
{
    size_t kl = strlen(key), o = 0;
    for (const char *p = q; p && *p; ) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            for (p += kl + 1; *p && *p != '&' && o + 1 < len; p++) {
                if (*p == '%' && p[1] && p[2]) {
                    char h[3] = { p[1], p[2], 0 };
                    out[o++] = (char)strtol(h, NULL, 16);
                    p += 2;
                } else out[o++] = *p == '+' ? ' ' : *p;
            }
            out[o] = 0;
            return 1;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    out[0] = 0;
    return 0;
}

/* wpa_supplicant prints SSIDs with printf escapes (\xNN, \\, \") */
static void unescape(const char *s, char *out, size_t len)
{
    size_t o = 0;
    for (; *s && o + 1 < len; s++) {
        if (*s == '\\' && s[1] == 'x' && s[2] && s[3]) {
            char h[3] = { s[2], s[3], 0 };
            out[o++] = (char)strtol(h, NULL, 16);
            s += 3;
        } else if (*s == '\\' && s[1]) out[o++] = *++s;
        else out[o++] = *s;
    }
    out[o] = 0;
}

/* id of the saved network with this SSID, or -1 */
static int wpa_find(const char *ssid)
{
    static char r[8192];
    char name[128];
    if (wpa_req("LIST_NETWORKS", r, sizeof r) <= 0) return -1;
    for (char *line = strtok(r, "\n"); line; line = strtok(NULL, "\n")) {
        char *t1 = strchr(line, '\t');
        if (!t1 || !isdigit((unsigned char)line[0])) continue;
        char *t2 = strchr(t1 + 1, '\t');
        if (t2) *t2 = 0;
        unescape(t1 + 1, name, sizeof name);
        if (!strcmp(name, ssid)) return atoi(line);
    }
    return -1;
}

static void wifi_persist(void)
{
    pid_t p;
    if (!wpa_ok("SAVE_CONFIG")) return;
    if ((p = fork()) == 0) {
        execl("/usr/local/sbin/qpam-bootctl", "qpam-bootctl", "wifi-save", WPA_CONF, (char *)NULL);
        _exit(127);
    }
    if (p > 0) waitpid(p, NULL, 0);
}

static void api_wifi_status(buf_t *b)
{
    static char r[4096], s[512];
    char state[32] = "", ssid[128] = "", ip[64] = "";
    int rssi = 0, ok = wpa_req("STATUS", r, sizeof r) > 0;

    for (char *line = ok ? strtok(r, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        if (!strncmp(line, "wpa_state=", 10)) snprintf(state, sizeof state, "%s", line + 10);
        else if (!strncmp(line, "ssid=", 5)) unescape(line + 5, ssid, sizeof ssid);
        else if (!strncmp(line, "ip_address=", 11)) snprintf(ip, sizeof ip, "%s", line + 11);
    }
    if (ok && !strcmp(state, "COMPLETED") && wpa_req("SIGNAL_POLL", s, sizeof s) > 0) {
        char *p = strstr(s, "RSSI=");
        if (p) rssi = atoi(p + 5);
    }
    bprintf(b, "{\"available\":%s,\"state\":", ok ? "true" : "false");
    bstr(b, state);
    BLIT(b, ",\"ssid\":"); bstr(b, ssid);
    BLIT(b, ",\"ip\":"); bstr(b, ip);
    bprintf(b, ",\"rssi\":%d}", rssi);
}

static void api_wifi_scan(buf_t *b, int go)
{
    static char r[32768];
    struct net { char ssid[128]; int sig; int secure, sae; } nets[64];
    int n = 0;

    if (go) wpa_ok("SCAN");
    if (wpa_req("SCAN_RESULTS", r, sizeof r) <= 0) { BLIT(b, "[]"); return; }
    char *save = NULL;
    for (char *line = strtok_r(r, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *f[5]; int k = 0;
        for (char *p = line; k < 5; ) {
            f[k++] = p;
            if (k == 5) break;
            p = strchr(p, '\t');
            if (!p) break;
            *p++ = 0;
        }
        if (k < 5 || !strcmp(f[0], "bssid / frequency / signal level / flags / ssid")) continue;
        char ssid[128];
        unescape(f[4], ssid, sizeof ssid);
        if (!ssid[0]) continue;                       /* hidden network */
        int sig = atoi(f[2]), i;
        int secure = strstr(f[3], "WPA") || strstr(f[3], "WEP") || strstr(f[3], "SAE") || strstr(f[3], "RSN");
        int sae = strstr(f[3], "SAE") && !strstr(f[3], "PSK");
        for (i = 0; i < n && strcmp(nets[i].ssid, ssid); i++) ;
        if (i == n) {
            if (n == 64) continue;
            snprintf(nets[n].ssid, sizeof nets[n].ssid, "%s", ssid);
            nets[n].sig = sig; nets[n].secure = secure; nets[n].sae = sae; n++;
        } else if (sig > nets[i].sig) nets[i].sig = sig;
    }
    /* strongest first */
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && nets[j].sig > nets[j - 1].sig; j--) {
            struct net t = nets[j]; nets[j] = nets[j - 1]; nets[j - 1] = t;
        }
    BLIT(b, "[");
    for (int i = 0; i < n; i++) {
        bprintf(b, "%s{\"ssid\":", i ? "," : "");
        bstr(b, nets[i].ssid);
        bprintf(b, ",\"signal\":%d,\"secure\":%s,\"sae\":%s,\"saved\":%s}", nets[i].sig,
                nets[i].secure ? "true" : "false", nets[i].sae ? "true" : "false",
                wpa_find(nets[i].ssid) >= 0 ? "true" : "false");
    }
    BLIT(b, "]");
}

static void api_wifi_connect(buf_t *b, const char *q)
{
    char ssid[128], psk[128], sae[8], cmd[512], r[64];
    int id;

    qstr(q, "ssid", ssid, sizeof ssid);
    qstr(q, "psk", psk, sizeof psk);
    qstr(q, "sae", sae, sizeof sae);
    if (!ssid[0] || strchr(psk, '\n') || (psk[0] && (strlen(psk) < 8 || strlen(psk) > 63))) {
        BLIT(b, "{\"ok\":false,\"error\":\"bad input\"}");
        return;
    }
    id = wpa_find(ssid);
    if (id < 0 || psk[0]) {            /* new network, or a new password for a saved one */
        if (id >= 0) { snprintf(cmd, sizeof cmd, "REMOVE_NETWORK %d", id); wpa_ok(cmd); }
        if (wpa_req("ADD_NETWORK", r, sizeof r) <= 0 || !isdigit((unsigned char)r[0])) {
            BLIT(b, "{\"ok\":false,\"error\":\"wpa_supplicant\"}");
            return;
        }
        id = atoi(r);
        int o = snprintf(cmd, sizeof cmd, "SET_NETWORK %d ssid ", id);
        for (const unsigned char *p = (const unsigned char *)ssid; *p && o < (int)sizeof cmd - 3; p++)
            o += snprintf(cmd + o, sizeof cmd - o, "%02x", *p);   /* hex: any byte is safe */
        wpa_ok(cmd);
        if (psk[0]) {
            snprintf(cmd, sizeof cmd, "SET_NETWORK %d psk \"%s\"", id, psk);
            wpa_ok(cmd);
            if (sae[0] == '1') {
                snprintf(cmd, sizeof cmd, "SET_NETWORK %d key_mgmt SAE", id); wpa_ok(cmd);
                snprintf(cmd, sizeof cmd, "SET_NETWORK %d ieee80211w 2", id); wpa_ok(cmd);
            }
        } else {
            snprintf(cmd, sizeof cmd, "SET_NETWORK %d key_mgmt NONE", id);
            wpa_ok(cmd);
        }
    }
    snprintf(cmd, sizeof cmd, "SELECT_NETWORK %d", id);
    bprintf(b, "{\"ok\":%s,\"id\":%d}", wpa_ok(cmd) ? "true" : "false", id);
}

static void api_wifi_forget(buf_t *b, const char *q)
{
    char ssid[128], cmd[64];
    int id;
    qstr(q, "ssid", ssid, sizeof ssid);
    id = wpa_find(ssid);
    if (id >= 0) {
        snprintf(cmd, sizeof cmd, "REMOVE_NETWORK %d", id);
        wpa_ok(cmd);
        wpa_ok("ENABLE_NETWORK all");
        wifi_persist();
    }
    bprintf(b, "{\"ok\":%s}", id >= 0 ? "true" : "false");
}

static int wifi_route(const char *url, const char *q, buf_t *b)
{
    char v[8];
    if (!strcmp(url, "/api/wifi/status")) api_wifi_status(b);
    else if (!strcmp(url, "/api/wifi/scan")) { qstr(q, "go", v, sizeof v); api_wifi_scan(b, v[0] == '1'); }
    else if (!strcmp(url, "/api/wifi/connect")) api_wifi_connect(b, q);
    else if (!strcmp(url, "/api/wifi/save")) {
        wpa_ok("ENABLE_NETWORK all");
        wifi_persist();
        BLIT(b, "{\"ok\":true}");
    } else if (!strcmp(url, "/api/wifi/forget")) api_wifi_forget(b, q);
    else if (!strcmp(url, "/api/wifi/power")) {
        qstr(q, "on", v, sizeof v);
        bprintf(b, "{\"ok\":%s}", wpa_ok(v[0] == '1' ? "RECONNECT" : "DISCONNECT") ? "true" : "false");
    } else return 0;
    return 1;
}
