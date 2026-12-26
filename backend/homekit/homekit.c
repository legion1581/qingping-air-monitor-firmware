/*
 * homekit: makes the monitor a HomeKit accessory (HAP over IP), so Apple's Home app reads it directly.
 * Temperature, humidity, CO2, air quality (PM2.5, PM10, VOC), light and battery, all read-only.
 *
 * Not certified by Apple: the Home app says so once while pairing. Written from the public protocol
 * description; crypto is Monocypher plus srp.inc.c. Readings come from airsvc (/api/homekit/values).
 *
 * Environment: HK_NAME, HK_HOST (its own mDNS host name), HK_VERSION, HK_SERIAL, HK_STATE, HK_STATUS, HK_IF.
 * State (identity, setup code, paired controllers): /data/qpam/homekit.state, mode 0600.
 * Status for the interface: /run/qpam/homekit.json, mode 0600. SIGUSR1: forget everything and start
 * over with a new identity and a new setup code.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "third_party/monocypher/monocypher.h"
#include "third_party/monocypher/monocypher-ed25519.h"

#define PORT 51826
#define API_PORT 8090
#define MAX_SESS 16
#define MAX_PAIR 16
#define MAX_REQ 8192
#define MAX_OUT (128 * 1024)
#define MAX_FAILS 100

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;

static volatile sig_atomic_t g_stop, g_reset;
static void on_sig(int s) { if (s == SIGUSR1) g_reset = 1; else g_stop = 1; }
static u64 now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static void lg(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); fflush(stdout); }
static void rnd(void *p, size_t n) { if (getrandom(p, n, 0) != (ssize_t)n) { lg("no random numbers"); exit(1); } }

typedef struct { u8 *p; size_t n, cap; } buf_t;
static void bput(buf_t *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) {
        size_t c = (b->n + n) * 2 + 64;
        u8 *p = realloc(b->p, c);
        if (!p) { lg("out of memory"); exit(1); }
        b->p = p; b->cap = c;
    }
    if (n) memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void bdrop(buf_t *b, size_t n) { memmove(b->p, b->p + n, b->n - n); b->n -= n; }
static void bfree(buf_t *b) { if (b->p) crypto_wipe(b->p, b->cap); free(b->p); memset(b, 0, sizeof *b); }
static void bf(buf_t *b, const char *f, ...)
{
    char t[512]; va_list a; va_start(a, f); int n = vsnprintf(t, sizeof t, f, a); va_end(a);
    bput(b, t, n < (int)sizeof t ? n : (int)sizeof t - 1);
}
static void bjs(buf_t *b, const char *s)
{
    bput(b, "\"", 1);
    for (; *s; s++) { if (*s == '"' || *s == '\\') bput(b, "\\", 1); if ((u8)*s >= 0x20) bput(b, s, 1); }
    bput(b, "\"", 1);
}

#include "srp.inc.c"

/* ------------------------------------------------------------------ identity and pairings */
typedef struct { char id[65]; u8 pk[32]; int admin; } pairing_t;
static struct {
    char id[18], code[11], setup[5];    /* AA:BB:CC:DD:EE:FF, 123-45-678, four letters or digits */
    u8 sk[64], pk[32], seed[32];
    unsigned cfg, cfg_hash; int fails, np;
    pairing_t p[MAX_PAIR];
} st;
static char g_name[96], g_inst[64], g_host[64], g_ver[32], g_serial[64];
static const char *env(const char *k, const char *d) { const char *v = getenv(k); return v && *v ? v : d; }

static void hex(char *o, const u8 *d, int n) { for (int i = 0; i < n; i++) sprintf(o + 2 * i, "%02x", d[i]); }
static int unhex(u8 *o, const char *s, int n)
{
    for (int i = 0; i < n; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return 0; o[i] = v; }
    return 1;
}
static int st_save(void)
{
    const char *path = env("HK_STATE", "/data/qpam/homekit.state"); char tmp[300], h[131];
    snprintf(tmp, sizeof tmp, "%s.new", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
    if (!f) { lg("%s: %s", tmp, strerror(errno)); if (fd >= 0) close(fd); return 0; }
    hex(h, st.seed, 32);
    fprintf(f, "id=%s\nseed=%s\ncode=%s\nsetup=%s\ncfg=%u %u\nfails=%d\n", st.id, h, st.code, st.setup, st.cfg, st.cfg_hash, st.fails);
    for (int i = 0; i < st.np; i++) { hex(h, st.p[i].pk, 32); fprintf(f, "pair=%s %d %s\n", h, st.p[i].admin, st.p[i].id); }
    int bad = fflush(f) || fsync(fd); bad |= fclose(f);
    if (bad || rename(tmp, path)) { lg("%s: not saved: %s", path, strerror(errno)); unlink(tmp); return 0; }
    return 1;
}
static void st_new(void)
{
    static const char C[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    u8 r[6]; u32 n; char d[9]; unsigned cfg = st.cfg, h = st.cfg_hash;
    crypto_wipe(&st, sizeof st); st.cfg = cfg ? cfg : 1; st.cfg_hash = h;
    rnd(r, 6); snprintf(st.id, sizeof st.id, "%02X:%02X:%02X:%02X:%02X:%02X", (r[0] & 0xfe) | 2, r[1], r[2], r[3], r[4], r[5]);
    rnd(st.seed, 32);
    do {                                    /* the protocol forbids 11111111 and the like, and 12345678 / 87654321 */
        do rnd(&n, 4); while (n >= 4200000000u);
        snprintf(d, sizeof d, "%08u", n % 100000000u);
    } while (strspn(d, (char[]){d[0], 0}) == 8 || !strcmp(d, "12345678") || !strcmp(d, "87654321"));
    snprintf(st.code, sizeof st.code, "%.3s-%.2s-%.3s", d, d + 3, d + 5);
    for (int i = 0; i < 4; i++) { u8 c; do rnd(&c, 1); while (c >= 252); st.setup[i] = C[c % 36]; }
}
static void st_keys(void) { u8 s[32]; memcpy(s, st.seed, 32); crypto_ed25519_key_pair(st.sk, st.pk, s); }
static void st_load(void)
{
    FILE *f = fopen(env("HK_STATE", "/data/qpam/homekit.state"), "re"); char l[256]; int have = 0;
    while (f && fgets(l, sizeof l, f)) {
        l[strcspn(l, "\n")] = 0;
        if (!strncmp(l, "id=", 3) && strlen(l) == 20) { strcpy(st.id, l + 3); have |= 1; }
        else if (!strncmp(l, "seed=", 5) && strlen(l) == 69 && unhex(st.seed, l + 5, 32)) have |= 2;
        else if (!strncmp(l, "code=", 5) && strlen(l) == 15) { strcpy(st.code, l + 5); have |= 4; }
        else if (!strncmp(l, "setup=", 6) && strlen(l) == 10) { strcpy(st.setup, l + 6); have |= 8; }
        else if (!strncmp(l, "cfg=", 4)) sscanf(l + 4, "%u %u", &st.cfg, &st.cfg_hash);
        else if (!strncmp(l, "fails=", 6)) st.fails = atoi(l + 6);
        else if (!strncmp(l, "pair=", 5) && strlen(l) > 72 && st.np < MAX_PAIR && unhex(st.p[st.np].pk, l + 5, 32)) {
            st.p[st.np].admin = l[70] == '1'; snprintf(st.p[st.np].id, sizeof st.p[0].id, "%.64s", l + 72); st.np++;
        }
    }
    if (f) fclose(f);
    if (have != 15) { if (f) lg("state file incomplete: new identity"); st_new(); st_save(); }
    st_keys();
}
static pairing_t *pair_find(const char *id) { for (int i = 0; i < st.np; i++) if (!strcmp(st.p[i].id, id)) return &st.p[i]; return NULL; }
static int admins(void) { int n = 0; for (int i = 0; i < st.np; i++) n += st.p[i].admin; return n; }
/* the QR code's text: X-HM:// + base 36 of (category, "IP" flag, setup code) + setup ID */
static void setup_uri(char out[24])
{
    char d[9]; snprintf(d, sizeof d, "%.3s%.2s%.3s", st.code, st.code + 4, st.code + 7);
    u64 v = (u64)10 << 31 | (u64)2 << 27 | strtoul(d, NULL, 10); char b[10];
    b[9] = 0;
    for (int i = 8; i >= 0; i--) { b[i] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[v % 36]; v /= 36; }
    snprintf(out, 24, "X-HM://%s%s", b, st.setup);
}

/* ------------------------------------------------------------------ announcement */
#define MD_TYPE "_hap._tcp.local"
#define MD_PORT PORT
#define MD_INST g_inst
#define MD_HOST g_host
#define MD_IFENV "HK_IF"
#include "../btproxy/mdns.inc.c"
static void md_txts(buf_t *d)
{
    char t[24], sh[12]; u8 h[64]; static const char B[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    sha_parts(h, 2, st.setup, (size_t)4, st.id, (size_t)17);
    u32 a = h[0] << 16 | h[1] << 8 | h[2], b = h[3] << 16;
    snprintf(sh, sizeof sh, "%c%c%c%c%c%c==", B[a >> 18], B[a >> 12 & 63], B[a >> 6 & 63], B[a & 63], B[b >> 18], B[b >> 12 & 63]);
    snprintf(t, sizeof t, "%u", st.cfg); md_txt(d, "c#", t);
    md_txt(d, "ff", "0"); md_txt(d, "id", st.id); md_txt(d, "md", "Air Monitor 2"); md_txt(d, "pv", "1.1"); md_txt(d, "s#", "1");
    md_txt(d, "sf", admins() ? "0" : "1"); md_txt(d, "ci", "10"); md_txt(d, "sh", sh);
}

/* ------------------------------------------------------------------ the accessory */
enum { V_AQ, V_PM25, V_PM10, V_VOC, V_CO2D, V_CO2, V_T, V_H, V_LUX, V_BATT, V_CHG, V_LOW, NV };
static const struct { const char *key; float step; } VAL[NV] = {       /* step: smallest change worth an event */
    {"aq", 1}, {"pm25", 1}, {"pm10", 1}, {"voc", 10}, {NULL, 1}, {"co2", 10}, {"t", .1f}, {"h", 1}, {"lux", 0}, {"batt", 1}, {"chg", 1}, {NULL, 1},
};
static struct { double v; int ok; } val[NV];

enum { F_STR, F_BOOL, F_U8, F_FLOAT };
enum { P_R = 1, P_W = 2, P_E = 4 };
enum { S_MAN = 100, S_MODEL, S_NAME, S_SERIAL, S_FW, S_PV, S_NONE };
typedef struct { int iid; const char *type; int fmt, perm, src; double min, max, step; const char *unit; } chr_t;
typedef struct { int iid; const char *type; const chr_t *c; int n; } svc_t;
static const chr_t c_info[] = {
    {2, "14", F_BOOL, P_W, S_NONE}, {3, "20", F_STR, P_R, S_MAN}, {4, "21", F_STR, P_R, S_MODEL},
    {5, "23", F_STR, P_R, S_NAME}, {6, "30", F_STR, P_R, S_SERIAL}, {7, "52", F_STR, P_R, S_FW} };
static const chr_t c_proto[] = {{9, "37", F_STR, P_R, S_PV}};
static const chr_t c_aq[] = {
    {11, "95", F_U8, P_R | P_E, V_AQ, 0, 5, 1}, {12, "C6", F_FLOAT, P_R | P_E, V_PM25, 0, 1000, 1},
    {13, "C7", F_FLOAT, P_R | P_E, V_PM10, 0, 1000, 1}, {14, "C8", F_FLOAT, P_R | P_E, V_VOC, 0, 1000, 1} };
static const chr_t c_co2[] = {{21, "92", F_U8, P_R | P_E, V_CO2D, 0, 1, 1}, {22, "93", F_FLOAT, P_R | P_E, V_CO2, 0, 100000, 1}};
static const chr_t c_t[] = {{31, "11", F_FLOAT, P_R | P_E, V_T, -40, 100, .1, "celsius"}};
static const chr_t c_h[] = {{41, "10", F_FLOAT, P_R | P_E, V_H, 0, 100, 1, "percentage"}};
static const chr_t c_lux[] = {{51, "6B", F_FLOAT, P_R | P_E, V_LUX, .0001, 100000, 0, "lux"}};
static const chr_t c_bat[] = {
    {61, "68", F_U8, P_R | P_E, V_BATT, 0, 100, 1, "percentage"}, {62, "8F", F_U8, P_R | P_E, V_CHG, 0, 2, 1}, {63, "79", F_U8, P_R | P_E, V_LOW, 0, 1, 1} };
#define SV(iid, type, c) {iid, type, c, sizeof c / sizeof c[0]}
static const svc_t SVC[] = {
    SV(1, "3E", c_info), SV(8, "A2", c_proto), SV(10, "8D", c_aq), SV(20, "97", c_co2), SV(30, "8A", c_t), SV(40, "82", c_h),
    SV(50, "84", c_lux), SV(60, "96", c_bat) };
#define NSVC (int)(sizeof SVC / sizeof SVC[0])
static const chr_t *chr_find(int iid)
{
    for (int s = 0; s < NSVC; s++) for (int i = 0; i < SVC[s].n; i++) if (SVC[s].c[i].iid == iid) return &SVC[s].c[i];
    return NULL;
}
static int chr_ok(const chr_t *c) { return c->src >= NV || val[c->src].ok; }
static void chr_val(buf_t *b, const chr_t *c)
{
    static const char *S[] = {"Qingping", "Air Monitor 2", g_name, g_serial, g_ver, "1.1.0"};
    if (c->src >= S_MAN) { bjs(b, S[c->src - S_MAN]); return; }
    double v = val[c->src].v;
    v = v < c->min ? c->min : v > c->max ? c->max : v;
    if (c->fmt == F_FLOAT) bf(b, c->src == V_LUX && v < 1 ? "%.4f" : "%.1f", v); else bf(b, "%d", (int)v);
}
static void chr_meta(buf_t *b, const chr_t *c)
{
    static const char *F[] = {"string", "bool", "uint8", "float"};
    bf(b, ",\"format\":\"%s\"", F[c->fmt]);
    if (c->unit) bf(b, ",\"unit\":\"%s\"", c->unit);
    if (c->max > c->min) { bf(b, ",\"minValue\":%g,\"maxValue\":%g", c->min, c->max); if (c->step) bf(b, ",\"minStep\":%g", c->step); }
}
static void chr_perms(buf_t *b, const chr_t *c)
{
    bf(b, ",\"perms\":[%s%s%s]", c->perm & P_R ? "\"pr\"" : "", c->perm & P_W ? "\"pw\"" : "", c->perm & P_E ? ",\"ev\"" : "");
}
static void acc_json(buf_t *b)
{
    bf(b, "{\"accessories\":[{\"aid\":1,\"services\":[");
    for (int s = 0; s < NSVC; s++) {
        bf(b, "%s{\"iid\":%d,\"type\":\"%s\",\"characteristics\":[", s ? "," : "", SVC[s].iid, SVC[s].type);
        for (int i = 0; i < SVC[s].n; i++) {
            const chr_t *c = &SVC[s].c[i];
            bf(b, "%s{\"iid\":%d,\"type\":\"%s\"", i ? "," : "", c->iid, c->type);
            chr_perms(b, c); chr_meta(b, c);
            if (c->perm & P_R) { bf(b, ",\"value\":"); chr_val(b, c); }
            bf(b, "}");
        }
        bf(b, "]}");
    }
    bf(b, "]}]}");
}
/* the configuration number goes up when the services or the firmware changed: controllers read them again */
static void cfg_check(void)
{
    u32 h = 2166136261u; char t[400];
#define HASH() for (char *p = t; *p; p++) h = (h ^ (u8)*p) * 16777619u
    for (int s = 0; s < NSVC; s++) for (int i = 0; i < SVC[s].n; i++) {
        const chr_t *c = &SVC[s].c[i];
        snprintf(t, sizeof t, "%d %s %d %s %d %d %g %g %g;", SVC[s].iid, SVC[s].type, c->iid, c->type, c->fmt, c->perm, c->min, c->max, c->step); HASH();
    }
    snprintf(t, sizeof t, "%s %s", g_name, g_ver); HASH();
    if (h == st.cfg_hash) return;
    if (st.cfg_hash) st.cfg = st.cfg >= 65535 ? 1 : st.cfg + 1;
    st.cfg_hash = h; st_save();
}

/* ------------------------------------------------------------------ sessions */
typedef struct {
    int fd, enc, admin, kill; char peer[46], who[65];
    buf_t in, pl, out;                  /* received, decrypted, to send */
    u8 kr[32], kw[32]; u64 nr, nw;      /* session keys and message counters: kr decrypts, kw encrypts */
    int vf; u8 vk[32], shared[32], mine[32], theirs[32];     /* pair verify under way */
    u64 ev;                             /* subscribed: bit = value index */
} sess_t;
static sess_t ss[MAX_SESS];
static struct { sess_t *o; int stage; u64 t; srp_t s; } ps;          /* pair setup, one at a time */

static void ps_end(void) { crypto_wipe(&ps, sizeof ps); }
static void sess_close(sess_t *c)
{
    if (ps.o == c) ps_end();
    close(c->fd); bfree(&c->in); bfree(&c->pl); bfree(&c->out);
    crypto_wipe(c, sizeof *c); c->fd = -1;
}
static void seal(u8 *ct, u8 mac[16], const u8 k[32], const u8 nonce[12], const void *ad, size_t an, const u8 *pt, size_t n)
{
    crypto_aead_ctx x; crypto_aead_init_ietf(&x, k, nonce); crypto_aead_write(&x, ct, mac, ad, an, pt, n); crypto_wipe(&x, sizeof x);
}
static int unseal(u8 *pt, const u8 k[32], const u8 nonce[12], const void *ad, size_t an, const u8 *ct, size_t n, const u8 mac[16])
{
    crypto_aead_ctx x; crypto_aead_init_ietf(&x, k, nonce); int r = crypto_aead_read(&x, pt, mac, ad, an, ct, n); crypto_wipe(&x, sizeof x);
    return !r;
}
static void ctr(u8 n[12], u64 *c) { memset(n, 0, 12); for (int i = 0; i < 8; i++) n[4 + i] = *c >> (8 * i); ++*c; }
static void sess_send(sess_t *c, const void *d, size_t n)
{
    const u8 *p = d;
    if (!c->enc) bput(&c->out, p, n);
    else while (n) {
        size_t k = n > 1024 ? 1024 : n; u8 f[2 + 1024 + 16], no[12] = {0};
        f[0] = k; f[1] = k >> 8; ctr(no, &c->nw); seal(f + 2, f + 2 + k, c->kw, no, f, 2, p, k);
        bput(&c->out, f, k + 18); p += k; n -= k;
    }
    if (c->out.n > MAX_OUT) c->kill = 1;
}
static void reply(sess_t *c, int code, const char *type, const buf_t *body)
{
    static const struct { int c; const char *t; } T[] = {{200, "OK"}, {204, "No Content"}, {207, "Multi-Status"}, {400, "Bad Request"},
        {404, "Not Found"}, {422, "Unprocessable Entity"}, {470, "Connection Authorization Required"}};
    const char *t = "Error"; buf_t b = {0};
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (T[i].c == code) t = T[i].t;
    bf(&b, "HTTP/1.1 %d %s\r\n", code, t);
    if (body) bf(&b, "Content-Type: %s\r\nContent-Length: %zu\r\n\r\n", type, body->n);
    else bf(&b, code == 204 ? "\r\n" : "Content-Length: 0\r\n\r\n");
    if (body) bput(&b, body->p, body->n);
    sess_send(c, b.p, b.n); bfree(&b);
}
#define JSON "application/hap+json"
#define TLV8 "application/pairing+tlv8"
static void status_json(sess_t *c, int code, int st_) { buf_t b = {0}; bf(&b, "{\"status\":%d}", st_); reply(c, code, JSON, &b); bfree(&b); }

/* ------------------------------------------------------------------ TLV8 */
enum { T_METHOD, T_ID, T_SALT, T_PK, T_PROOF, T_DATA, T_STATE, T_ERR, T_SIG = 10, T_PERM = 11, T_SEP = 255 };
enum { E_AUTH = 2, E_PEERS = 4, E_TRIES = 5, E_UNAVAIL = 6, E_BUSY = 7, E_UNKNOWN = 1 };
static void tput(buf_t *b, int t, const void *d, size_t n)
{
    const u8 *p = d;
    do { u8 h[2] = {t, n > 255 ? 255 : n}; bput(b, h, 2); bput(b, p, h[1]); p += h[1]; n -= h[1]; } while (n);
}
static void tbyte(buf_t *b, int t, u8 v) { tput(b, t, &v, 1); }
/* one value, its fragments joined; returns its length or -1 */
static int tget(const u8 *p, size_t n, int t, u8 *out, size_t max)
{
    size_t k = 0; int in = 0;
    for (size_t o = 0; o + 2 <= n;) {
        size_t l = p[o + 1];
        if (o + 2 + l > n) return -1;
        if (p[o] == t) { if (k + l > max) return -1; memcpy(out + k, p + o + 2, l); k += l; in = 1; if (l < 255) break; }
        else if (in) break;
        o += 2 + l;
    }
    return in ? (int)k : -1;
}
static int tid(const u8 *p, size_t n, char id[65])      /* a controller's identifier: printable, no spaces */
{
    int l = tget(p, n, T_ID, (u8 *)id, 64);
    if (l < 1) return 0;
    for (int i = 0; i < l; i++) if (id[i] <= ' ' || id[i] > '~') return 0;
    id[l] = 0; return 1;
}
static void hkdf(u8 out[32], const u8 *ikm, size_t n, const char *salt, const char *info)
{
    crypto_sha512_hkdf(out, 32, ikm, n, (const u8 *)salt, strlen(salt), (const u8 *)info, strlen(info));
}
static void lnonce(u8 n[12], const char *s) { memset(n, 0, 4); memcpy(n + 4, s, 8); }
static void tseal(buf_t *r, const u8 k[32], const char *label, const buf_t *in)
{
    u8 n[12], t[512]; lnonce(n, label);
    if (in->n + 16 > sizeof t) return;
    seal(t, t + in->n, k, n, NULL, 0, in->p, in->n); tput(r, T_DATA, t, in->n + 16);
}
/* the encrypted part of a request; returns its length or -1 */
static int topen(const u8 *d, size_t n, const u8 k[32], const char *label, u8 *out, size_t max)
{
    u8 no[12], t[1024]; int l = tget(d, n, T_DATA, t, sizeof t); lnonce(no, label);
    if (l < 16 || (size_t)l - 16 > max || !unseal(out, k, no, NULL, 0, t, l - 16, t + l - 16)) return -1;
    return l - 16;
}
static void terr(sess_t *c, int state, int err)
{
    buf_t r = {0}; tbyte(&r, T_STATE, state); tbyte(&r, T_ERR, err); reply(c, 200, TLV8, &r); bfree(&r);
}

/* ------------------------------------------------------------------ pairing */
static void pair_setup(sess_t *c, const u8 *d, size_t n)
{
    u8 s = 0, k[32]; buf_t r = {0}, in = {0};
    if (tget(d, n, T_STATE, &s, 1) != 1) { reply(c, 400, NULL, NULL); return; }
    if (s == 1) {
        if (admins()) { terr(c, 2, E_UNAVAIL); return; }
        if (st.fails >= MAX_FAILS) { terr(c, 2, E_TRIES); return; }
        if (ps.o && ps.o != c && now_ms() - ps.t < 300000) { terr(c, 2, E_BUSY); return; }
        ps_end(); ps.o = c; ps.stage = 1; ps.t = now_ms(); srp_start(&ps.s, st.code);
        lg("%s: pairing started", c->peer);
        tbyte(&r, T_STATE, 2); tput(&r, T_PK, ps.s.B, LB); tput(&r, T_SALT, ps.s.salt, 16); reply(c, 200, TLV8, &r); bfree(&r);
    } else if (s == 3 && ps.o == c && ps.stage == 1) {
        u8 A[LB], M[64]; int an = tget(d, n, T_PK, A, LB), mn = tget(d, n, T_PROOF, M, 64);
        if (an < 1 || mn != 64 || !srp_check(&ps.s, A, an, M)) {
            st.fails++; st_save(); ps_end(); lg("%s: wrong setup code", c->peer); terr(c, 4, E_AUTH); return;
        }
        ps.stage = 2; tbyte(&r, T_STATE, 4); tput(&r, T_PROOF, ps.s.M2, 64); reply(c, 200, TLV8, &r); bfree(&r);
    } else if (s == 5 && ps.o == c && ps.stage == 2) {
        u8 t[512], x[32], sig[64], pk[32]; char id[65]; int tn;
        hkdf(k, ps.s.K, 64, "Pair-Setup-Encrypt-Salt", "Pair-Setup-Encrypt-Info");
        tn = topen(d, n, k, "PS-Msg05", t, sizeof t);
        hkdf(x, ps.s.K, 64, "Pair-Setup-Controller-Sign-Salt", "Pair-Setup-Controller-Sign-Info");
        int ok = tn > 0 && tid(t, tn, id) && tget(t, tn, T_PK, pk, 32) == 32 && tget(t, tn, T_SIG, sig, 64) == 64;
        if (ok) { bput(&in, x, 32); bput(&in, id, strlen(id)); bput(&in, pk, 32); ok = !crypto_ed25519_check(sig, pk, in.p, in.n); in.n = 0; }
        if (!ok) { ps_end(); lg("%s: pairing refused", c->peer); terr(c, 6, E_AUTH); bfree(&in); return; }
        hkdf(x, ps.s.K, 64, "Pair-Setup-Accessory-Sign-Salt", "Pair-Setup-Accessory-Sign-Info");
        bput(&in, x, 32); bput(&in, st.id, 17); bput(&in, st.pk, 32); crypto_ed25519_sign(sig, st.sk, in.p, in.n); in.n = 0;
        st.np = 1; st.fails = 0; memcpy(st.p[0].pk, pk, 32); strcpy(st.p[0].id, id); st.p[0].admin = 1;
        if (!st_save()) { st.np = 0; ps_end(); terr(c, 6, E_UNKNOWN); bfree(&in); return; }
        tput(&in, T_ID, st.id, 17); tput(&in, T_PK, st.pk, 32); tput(&in, T_SIG, sig, 64);
        tbyte(&r, T_STATE, 6); tseal(&r, k, "PS-Msg06", &in); reply(c, 200, TLV8, &r);
        bfree(&r); bfree(&in); ps_end(); md_say = 3; lg("%s: paired with %s", c->peer, id);
    } else terr(c, s + 1, E_AUTH);
    crypto_wipe(k, sizeof k);
}
static void pair_verify(sess_t *c, const u8 *d, size_t n)
{
    u8 s = 0, sig[64]; buf_t r = {0}, in = {0};
    if (tget(d, n, T_STATE, &s, 1) != 1) { reply(c, 400, NULL, NULL); return; }
    if (s == 1) {
        u8 sk[32];
        if (tget(d, n, T_PK, c->theirs, 32) != 32) { terr(c, 2, E_AUTH); return; }
        rnd(sk, 32); crypto_x25519_public_key(c->mine, sk); crypto_x25519(c->shared, sk, c->theirs); crypto_wipe(sk, 32);
        bput(&in, c->mine, 32); bput(&in, st.id, 17); bput(&in, c->theirs, 32); crypto_ed25519_sign(sig, st.sk, in.p, in.n); in.n = 0;
        hkdf(c->vk, c->shared, 32, "Pair-Verify-Encrypt-Salt", "Pair-Verify-Encrypt-Info");
        tput(&in, T_ID, st.id, 17); tput(&in, T_SIG, sig, 64);
        tbyte(&r, T_STATE, 2); tput(&r, T_PK, c->mine, 32); tseal(&r, c->vk, "PV-Msg02", &in);
        c->vf = 1; reply(c, 200, TLV8, &r); bfree(&r); bfree(&in); return;
    }
    if (s != 3 || !c->vf) { terr(c, s + 1, E_AUTH); return; }
    u8 t[512]; char id[65]; int tn = topen(d, n, c->vk, "PV-Msg03", t, sizeof t); pairing_t *p = NULL; c->vf = 0;
    if (tn > 0 && tid(t, tn, id) && tget(t, tn, T_SIG, sig, 64) == 64 && (p = pair_find(id))) {
        bput(&in, c->theirs, 32); bput(&in, id, strlen(id)); bput(&in, c->mine, 32);
        if (crypto_ed25519_check(sig, p->pk, in.p, in.n)) p = NULL;
        bfree(&in);
    }
    if (!p) { lg("%s: unknown controller", c->peer); terr(c, 4, E_AUTH); return; }
    tbyte(&r, T_STATE, 4); reply(c, 200, TLV8, &r); bfree(&r);      /* the last message in the clear */
    hkdf(c->kw, c->shared, 32, "Control-Salt", "Control-Read-Encryption-Key");
    hkdf(c->kr, c->shared, 32, "Control-Salt", "Control-Write-Encryption-Key");
    crypto_wipe(c->shared, 32); crypto_wipe(c->vk, 32);
    c->nr = c->nw = 0; c->enc = 1; c->admin = p->admin; strcpy(c->who, id);
}
static void pairings(sess_t *c, const u8 *d, size_t n)
{
    u8 s = 0, m = 0, pk[32], pm = 0; char id[65]; buf_t r = {0};
    if (tget(d, n, T_STATE, &s, 1) != 1 || s != 1 || tget(d, n, T_METHOD, &m, 1) != 1) { reply(c, 400, NULL, NULL); return; }
    if (!c->admin) { terr(c, 2, E_AUTH); return; }
    tbyte(&r, T_STATE, 2);
    if (m == 5) {
        for (int i = 0; i < st.np; i++) {
            if (i) tput(&r, T_SEP, "", 0);
            tput(&r, T_ID, st.p[i].id, strlen(st.p[i].id)); tput(&r, T_PK, st.p[i].pk, 32); tbyte(&r, T_PERM, st.p[i].admin);
        }
    } else if (m == 3 && tid(d, n, id) && tget(d, n, T_PK, pk, 32) == 32 && tget(d, n, T_PERM, &pm, 1) == 1) {
        pairing_t *p = pair_find(id);
        if (p && memcmp(p->pk, pk, 32)) { terr(c, 2, E_UNKNOWN); bfree(&r); return; }
        if (!p) {
            if (st.np == MAX_PAIR) { terr(c, 2, E_PEERS); bfree(&r); return; }
            p = &st.p[st.np++]; strcpy(p->id, id); memcpy(p->pk, pk, 32);
        }
        p->admin = pm & 1; st_save(); lg("%s: controller %s added", c->peer, id);
        for (int i = 0; i < MAX_SESS; i++) if (ss[i].fd >= 0 && ss[i].enc && !strcmp(ss[i].who, id)) ss[i].admin = pm & 1;
    } else if (m == 4 && tid(d, n, id)) {
        pairing_t *p = pair_find(id);
        if (p) { memmove(p, p + 1, (char *)&st.p[--st.np] - (char *)p); lg("%s: controller %s removed", c->peer, id); }
        if (!admins()) { if (p) lg("no longer paired"); st.np = 0; }
        st_save(); md_say = 3;
        /* its connections end once the answer is out */
        for (int i = 0; i < MAX_SESS; i++) if (ss[i].fd >= 0 && ss[i].enc && !pair_find(ss[i].who)) ss[i].kill = 2;
    } else { bfree(&r); reply(c, 400, NULL, NULL); return; }
    reply(c, 200, TLV8, &r); bfree(&r);
}

/* ------------------------------------------------------------------ readings from airsvc */
static int api_get(const char *path, char *out, size_t max)
{
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(API_PORT), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    struct timeval tv = {1, 500000}; char q[128]; size_t n = 0; ssize_t k;
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int l = snprintf(q, sizeof q, "GET %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n", path);
    if (s < 0 || connect(s, (void *)&a, sizeof a) || send(s, q, l, MSG_NOSIGNAL) != l) { if (s >= 0) close(s); return 0; }
    while (n < max - 1 && (k = recv(s, out + n, max - 1 - n, 0)) > 0) { n += k; out[n] = 0; if (strstr(out, "\r\n\r\n") && strchr(out, '}')) break; }
    close(s); out[n] = 0;
    char *b = strstr(out, "\r\n\r\n");
    if (!b || strncmp(out, "HTTP/1.", 7) || strncmp(out + 8, " 200", 4)) return 0;
    memmove(out, b + 4, strlen(b + 4) + 1); return 1;
}
static void set_val(int i, double v, int ok, u64 *chg)
{
    double step = i == V_LUX ? fmax(1, fabs(val[i].v) * .1) : VAL[i].step;
    if (!ok) { val[i].ok = 0; return; }
    if (val[i].ok && fabs(v - val[i].v) < step - 1e-3) return;
    val[i].v = v; val[i].ok = 1; *chg |= 1ull << i;
}
static void events(u64 chg)
{
    for (int k = 0; k < MAX_SESS; k++) {
        sess_t *c = &ss[k]; buf_t b = {0}, m = {0}; int n = 0;
        if (c->fd < 0 || !c->enc || !(c->ev & chg)) continue;
        bf(&b, "{\"characteristics\":[");
        for (int s = 0; s < NSVC; s++) for (int i = 0; i < SVC[s].n; i++) {
            const chr_t *h = &SVC[s].c[i];
            if (h->src < NV && c->ev & chg & 1ull << h->src) { bf(&b, "%s{\"aid\":1,\"iid\":%d,\"value\":", n++ ? "," : "", h->iid); chr_val(&b, h); bf(&b, "}"); }
        }
        bf(&b, "]}");
        bf(&m, "EVENT/1.0 200 OK\r\nContent-Type: " JSON "\r\nContent-Length: %zu\r\n\r\n", b.n); bput(&m, b.p, b.n);
        sess_send(c, m.p, m.n); bfree(&b); bfree(&m);
    }
}
static void readings(u64 t)
{
    static u64 last, good; int live = 0; char j[2048]; u64 chg = 0;
    for (int i = 0; i < MAX_SESS; i++) live |= ss[i].fd >= 0 && ss[i].enc;
    if (last && t - last < (live ? 2000 : 10000)) return;
    last = t;
    if (!api_get("/api/homekit/values", j, sizeof j)) {
        if (t - good > 30000) for (int i = 0; i < NV; i++) val[i].ok = 0;
        return;
    }
    good = t;
    for (int i = 0; i < NV; i++) {
        char k[16], *p; double v = 0; int ok;
        if (!VAL[i].key) continue;
        snprintf(k, sizeof k, "\"%s\":", VAL[i].key);
        ok = (p = strstr(j, k)) && (p[strlen(k)] == '-' || (p[strlen(k)] >= '0' && p[strlen(k)] <= '9'));
        if (ok) v = strtod(p + strlen(k), NULL);
        set_val(i, v, ok, &chg);
    }
    /* "CO2 detected" makes the Home app warn: on from 2000 ppm, off again below 1800 */
    set_val(V_CO2D, val[V_CO2].v >= (val[V_CO2D].v ? 1800 : 2000), val[V_CO2].ok, &chg);
    set_val(V_LOW, val[V_BATT].v <= 15 && !val[V_CHG].v, val[V_BATT].ok, &chg);
    if (chg) events(chg);
}

/* ------------------------------------------------------------------ requests */
static void get_chars(sess_t *c, const char *q)
{
    const char *ids = strstr(q, "id="); buf_t o = {0}, b = {0}; int n = 0, bad = 0, ids_n[64], res[64];
    int meta = strstr(q, "meta=1") != NULL, perms = strstr(q, "perms=1") != NULL, type = strstr(q, "type=1") != NULL, ev = strstr(q, "ev=1") != NULL;
    if (!ids) { status_json(c, 400, -70410); return; }
    for (const char *p = ids + 3; *p && *p != '&' && n < 64;) {
        int aid, iid, l = 0;
        if (sscanf(p, "%d.%d%n", &aid, &iid, &l) != 2 || !l) { status_json(c, 400, -70410); return; }
        const chr_t *h = aid == 1 ? chr_find(iid) : NULL;
        ids_n[n] = iid; res[n] = !h ? -70409 : !(h->perm & P_R) ? -70405 : !chr_ok(h) ? -70402 : 0;
        if (aid != 1) ids_n[n] = -iid;
        bad |= res[n++]; p += l; if (*p == ',') p++; else break;
    }
    bf(&b, "{\"characteristics\":[");
    for (int i = 0; i < n; i++) {
        const chr_t *h = ids_n[i] > 0 ? chr_find(ids_n[i]) : NULL;
        bf(&b, "%s{\"aid\":%d,\"iid\":%d", i ? "," : "", ids_n[i] < 0 ? 0 : 1, abs(ids_n[i]));
        if (!res[i]) { bf(&b, ",\"value\":"); chr_val(&b, h); }
        if (bad) bf(&b, ",\"status\":%d", res[i]);
        if (h && type) bf(&b, ",\"type\":\"%s\"", h->type);
        if (h && perms) chr_perms(&b, h);
        if (h && meta) chr_meta(&b, h);
        if (h && ev && h->perm & P_E) bf(&b, ",\"ev\":%s", c->ev & 1ull << h->src ? "true" : "false");
        bf(&b, "}");
    }
    bf(&b, "]}"); reply(c, bad ? 207 : 200, JSON, &b); bfree(&b); bfree(&o);
}
/* the value behind "key": inside one flat object, or NULL */
static const char *jkey(const char *o, const char *e, const char *key)
{
    char k[24]; int l = snprintf(k, sizeof k, "\"%s\"", key);
    const char *p = memmem(o, e - o, k, l);
    if (!p) return NULL;
    for (p += l; p < e && (*p == ' ' || *p == ':'); p++) ;
    return p < e ? p : NULL;
}
static void identify(void) { char o[512]; lg("identify"); api_get("/api/homekit/identify", o, sizeof o); }
static void put_chars(sess_t *c, const char *d)
{
    const char *p = strchr(d, '['); buf_t b = {0}; int n = 0, bad = 0, ident = 0;
    bf(&b, "{\"characteristics\":[");
    while (p && (p = strchr(p, '{')) && n < 64) {
        const char *e = strchr(p, '}'), *a, *i, *v; int r = 0;
        if (!e) break;
        a = jkey(p, e, "aid"); i = jkey(p, e, "iid");
        if (!a || !i) { bfree(&b); status_json(c, 400, -70410); return; }
        int aid = atoi(a), iid = atoi(i); const chr_t *h = aid == 1 ? chr_find(iid) : NULL;
        if (!h) r = -70409;
        else {
            if ((v = jkey(p, e, "ev"))) {
                if (!(h->perm & P_E)) r = -70406;
                else if (*v == 't' || *v == '1') c->ev |= 1ull << h->src; else c->ev &= ~(1ull << h->src);
            }
            if ((v = jkey(p, e, "value"))) { if (!(h->perm & P_W)) r = -70404; else if (*v == 't' || *v == '1') ident = 1; }
        }
        bf(&b, "%s{\"aid\":%d,\"iid\":%d,\"status\":%d}", n++ ? "," : "", aid, iid, r);
        bad |= r; p = e + 1;
    }
    bf(&b, "]}");
    if (!n) status_json(c, 400, -70410);
    else if (bad) reply(c, 207, JSON, &b);
    else reply(c, 204, NULL, NULL);
    bfree(&b);
    if (ident) identify();
}
static void request(sess_t *c, const char *m, char *url, const char *body, size_t n)
{
    char *q = strchr(url, '?'); int post = !strcmp(m, "POST"), get = !strcmp(m, "GET"), put = !strcmp(m, "PUT"); buf_t b = {0};
    if (q) *q++ = 0; else q = "";
    if (post && !strcmp(url, "/pair-setup") && !c->enc) pair_setup(c, (const u8 *)body, n);
    else if (post && !strcmp(url, "/pair-verify") && !c->enc) pair_verify(c, (const u8 *)body, n);
    else if (post && !strcmp(url, "/identify")) {
        if (admins()) status_json(c, 400, -70401); else { reply(c, 204, NULL, NULL); identify(); }
    }
    else if (!c->enc) status_json(c, 470, -70401);
    else if (post && !strcmp(url, "/pairings")) pairings(c, (const u8 *)body, n);
    else if (get && !strcmp(url, "/accessories")) { acc_json(&b); reply(c, 200, JSON, &b); bfree(&b); }
    else if (get && !strcmp(url, "/characteristics")) get_chars(c, q);
    else if (put && !strcmp(url, "/characteristics")) put_chars(c, body);
    else if (put && !strcmp(url, "/prepare")) status_json(c, 200, 0);
    else status_json(c, 404, -70409);
}
/* takes whole HTTP requests out of b; 0 = drop the connection */
static int http(sess_t *c, buf_t *b)
{
    while (b->n && !c->kill) {
        char m[8], url[1024]; size_t len = 0;
        char *e = memmem(b->p, b->n, "\r\n\r\n", 4);
        if (!e) return b->n < MAX_REQ;
        size_t hn = e + 4 - (char *)b->p; *e = 0;
        if (memchr(b->p, 0, hn - 4) || sscanf((char *)b->p, "%7s %1023s", m, url) != 2) return 0;
        char *cl = strcasestr((char *)b->p, "\r\nContent-Length:");
        if (cl) len = strtoul(cl + 17, NULL, 10);
        *e = '\r';
        if (len > MAX_REQ) return 0;
        if (b->n < hn + len) return 1;
        char *body = malloc(len + 1); if (!body) return 0;
        memcpy(body, b->p + hn, len); body[len] = 0; bdrop(b, hn + len);
        request(c, m, url, body, len);
        crypto_wipe(body, len); free(body);
        if (c->enc && b == &c->in) return 1;            /* what follows is encrypted */
    }
    return 1;
}
static int sess_rx(sess_t *c)
{
    u8 t[4096]; ssize_t k = recv(c->fd, t, sizeof t, MSG_DONTWAIT);
    if (k <= 0) return k < 0 && (errno == EAGAIN || errno == EINTR);
    bput(&c->in, t, k);
    if (!c->enc && !http(c, &c->in)) return 0;
    while (c->enc && c->in.n >= 2 && !c->kill) {
        size_t n = c->in.p[0] | c->in.p[1] << 8; u8 pt[1024], no[12] = {0};
        if (n > 1024) return 0;
        if (c->in.n < n + 18) break;
        ctr(no, &c->nr);
        if (!unseal(pt, c->kr, no, c->in.p, 2, c->in.p + 2, n, c->in.p + 2 + n)) { lg("%s: bad message", c->peer); return 0; }
        bput(&c->pl, pt, n); bdrop(&c->in, n + 18);
        if (!http(c, &c->pl)) return 0;
    }
    return 1;
}
static int sess_tx(sess_t *c)
{
    while (c->out.n) {
        ssize_t k = send(c->fd, c->out.p, c->out.n, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (k < 0) return errno == EAGAIN || errno == EINTR;
        bdrop(&c->out, k);
    }
    return 1;
}

/* ------------------------------------------------------------------ main loop */
static void status(void)
{
    static char last[400]; char t[400], uri[24]; int n = 0;
    for (int i = 0; i < MAX_SESS; i++) n += ss[i].fd >= 0 && ss[i].enc;
    setup_uri(uri);
    snprintf(t, sizeof t, "{\"paired\":%d,\"controllers\":%d,\"clients\":%d,\"pairing\":%d,\"locked\":%d,\"code\":\"%s\",\"uri\":\"%s\"}\n",
             admins() > 0, st.np, n, ps.o != NULL, st.fails >= MAX_FAILS, st.code, uri);
    if (!strcmp(t, last)) return;
    const char *path = env("HK_STATUS", "/run/qpam/homekit.json"); char tmp[300]; snprintf(tmp, sizeof tmp, "%s.new", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    if (write(fd, t, strlen(t)) == (ssize_t)strlen(t) && !rename(tmp, path)) strcpy(last, t);
    close(fd);
}
static void names(void)
{
    snprintf(g_name, sizeof g_name, "%.60s", env("HK_NAME", "Air Monitor 2")); snprintf(g_ver, sizeof g_ver, "%.31s", env("HK_VERSION", "0.0.0"));
    snprintf(g_host, sizeof g_host, "%.60s", env("HK_HOST", "air-monitor-2-homekit"));
    snprintf(g_serial, sizeof g_serial, "%.63s", env("HK_SERIAL", "qpam-cgs2"));
    /* unique on the network: the name plus the end of the identity */
    snprintf(g_inst, sizeof g_inst, "%.50s %.2s%.2s", g_name, st.id + 12, st.id + 15);
    for (char *p = g_inst; *p; p++) if (*p == '.') *p = ' ';
}
int main(void)
{
    struct sigaction sa = {.sa_handler = on_sig};
    sigaction(SIGUSR1, &sa, 0); sigaction(SIGTERM, &sa, 0); sigaction(SIGINT, &sa, 0); signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < MAX_SESS; i++) ss[i].fd = -1;
    bn_init(); st_load(); names(); cfg_check();
    int ls = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), on = 1;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PORT)};
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (ls < 0 || bind(ls, (void *)&a, sizeof a) || listen(ls, 8)) { lg("port %d: %s", PORT, strerror(errno)); return 1; }
    lg("homekit %s: %s, %s, port %d, %d paired", g_ver, g_inst, st.id, PORT, st.np);
    while (!g_stop) {
        if (g_reset) {
            g_reset = 0; lg("reset: new identity and setup code"); md_send(1);
            for (int i = 0; i < MAX_SESS; i++) if (ss[i].fd >= 0) sess_close(&ss[i]);
            st_new(); st_save(); st_keys(); names(); md_say = 3;
        }
        u64 t = now_ms();
        if (ps.o && t - ps.t > 300000) ps_end();
        readings(t); md_tick(t);
        struct pollfd pf[2 + MAX_SESS]; pf[0] = (struct pollfd){ls, POLLIN, 0}; pf[1] = (struct pollfd){md_fd, POLLIN, 0};
        for (int i = 0; i < MAX_SESS; i++) {
            if (ss[i].fd >= 0 && (!sess_tx(&ss[i]) || ss[i].kill == 1 || (ss[i].kill && !ss[i].out.n))) sess_close(&ss[i]);
            pf[2 + i] = (struct pollfd){ss[i].fd, POLLIN | (ss[i].fd >= 0 && ss[i].out.n ? POLLOUT : 0), 0};
        }
        status();
        if (poll(pf, 2 + MAX_SESS, 1000) < 0) continue;
        if (pf[1].revents) md_rx();
        for (int i = 0; i < MAX_SESS; i++) if (ss[i].fd >= 0 && pf[2 + i].revents & (POLLIN | POLLERR | POLLHUP) && !sess_rx(&ss[i])) sess_close(&ss[i]);
        if (pf[0].revents) {
            struct sockaddr_in p; socklen_t l = sizeof p; int fd = accept4(ls, (void *)&p, &l, SOCK_CLOEXEC | SOCK_NONBLOCK), i;
            if (fd < 0) continue;
            for (i = 0; i < MAX_SESS && ss[i].fd >= 0; i++) ;
            if (i == MAX_SESS) for (i = 0; i < MAX_SESS && ss[i].enc; i++) ;        /* full: an unverified one makes room */
            if (i == MAX_SESS) { close(fd); continue; }
            if (ss[i].fd >= 0) sess_close(&ss[i]);
            int idle = 60, intvl = 15, cnt = 4;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on); setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle); setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof intvl);
            setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof cnt);
            ss[i].fd = fd; inet_ntop(AF_INET, &p.sin_addr, ss[i].peer, sizeof ss[i].peer);
        }
    }
    md_send(1);
    unlink(env("HK_STATUS", "/run/qpam/homekit.json"));
    lg("stopped");
    return 0;
}
