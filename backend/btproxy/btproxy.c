/*
 * btproxy: Bluetooth proxy for Home Assistant. Speaks the ESPHome native API (plaintext, TCP 6053), so
 * Home Assistant's ESPHome integration uses this monitor's Bluetooth adapter: it gets every BLE
 * advertisement heard here, and can connect to devices (GATT read, write, notify; MAX_CONN at once).
 *
 * Works next to bluetoothd: scanning goes through a raw HCI socket, connections through the kernel's
 * L2CAP sockets (ATT channel). The kernel scans by itself to find a device it connects to, and
 * bluetoothctl scans for the settings page: our scan steps aside for both (SIGUSR1 = pause 14 s).
 *
 * Environment: BTPROXY_NAME (node name, default the host name), BTPROXY_FRIENDLY, BTPROXY_VERSION.
 * Status for the interface: /run/qpam/btproxy.json. No authentication, like an ESPHome device without
 * a key: anyone on the local network can use it while it is on.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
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
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define PORT 6053
#define MAX_CLIENT 4
#define MAX_CONN 3
#define MAX_FRAME 65536
#define MAX_OUT (512 * 1024)
#define FEATURES (1 | 2 | 4 | 16 | 32 | 64) /* passive scan, connections, remote cache, clear cache, raw adverts, scanner state */

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;

static volatile sig_atomic_t g_pause, g_stop;
static u64 now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static void lg(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); putchar('\n'); fflush(stdout); }

/* ------------------------------------------------------------------ protobuf */
typedef struct { u8 *p; size_t n, cap; } buf_t;
static void bput(buf_t *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) {
        size_t c = (b->n + n) * 2 + 64;
        u8 *p = realloc(b->p, c);
        if (!p) { lg("out of memory"); exit(1); }
        b->p = p; b->cap = c;
    }
    memcpy(b->p + b->n, d, n); b->n += n;
}
static void bvar(buf_t *b, u64 v) { u8 t[10]; int n = 0; do { t[n] = v & 0x7f; v >>= 7; if (v) t[n] |= 0x80; n++; } while (v); bput(b, t, n); }
static void pu(buf_t *b, int f, u64 v) { if (v) { bvar(b, f << 3); bvar(b, v); } }
static void pi(buf_t *b, int f, int v) { pu(b, f, (u64)(int64_t)v); }
static void ps(buf_t *b, int f, int v) { pu(b, f, ((u32)v << 1) ^ (u32)(v >> 31)); }
static void pb(buf_t *b, int f, const void *d, size_t n) { bvar(b, f << 3 | 2); bvar(b, n); bput(b, d, n); }
static void pstr(buf_t *b, int f, const char *s) { if (*s) pb(b, f, s, strlen(s)); }
static int gvar(const u8 **p, const u8 *e, u64 *v)
{
    *v = 0;
    for (int s = 0; s < 64 && *p < e; s += 7) { u8 c = *(*p)++; *v |= (u64)(c & 0x7f) << s; if (!(c & 0x80)) return 1; }
    return 0;
}
/* the requests are flat: up to 5 varint fields and one bytes field */
typedef struct { u64 v[8]; const u8 *d; size_t dn; } req_t;
static int parse(const u8 *p, size_t n, req_t *r)
{
    const u8 *e = p + n; u64 k, v;
    memset(r, 0, sizeof *r);
    while (p < e) {
        if (!gvar(&p, e, &k)) return 0;
        int f = k >> 3;
        switch (k & 7) {
        case 0: if (!gvar(&p, e, &v)) return 0; if (f > 0 && f < 8) r->v[f] = v; break;
        case 1: if (e - p < 8) return 0; p += 8; break;
        case 5: if (e - p < 4) return 0; p += 4; break;
        case 2: if (!gvar(&p, e, &v) || v > (u64)(e - p)) return 0; r->d = p; r->dn = v; p += v; break;
        default: return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ state */
typedef struct { int fd, sub, freesub, hello; char peer[64], info[96]; buf_t in, out; } client_t;
static client_t cl[MAX_CLIENT];

enum { OP_READ, OP_WRITE, OP_SERVICES };
typedef struct op { struct op *next; int type; u16 handle; size_t n; u8 d[]; } op_t;
typedef struct { u16 start, end; u8 uuid[16]; } svc_t;
typedef struct { u16 decl, val; u8 prop, uuid[16]; int svc; } chr_t;
typedef struct { u16 h; u8 uuid[16]; int chr; } dsc_t;
enum { C_FREE, C_WAIT, C_CONNECT, C_MTU, C_READY };
typedef struct {
    int st, fd, busy, stage, si, ci; client_t *c;
    u64 addr, since, sent; int atype; u16 mtu, from;
    op_t *q; buf_t val;
    svc_t *sv; int nsv; chr_t *ch; int nch; dsc_t *ds; int nds;
} conn_t;
static conn_t cn[MAX_CONN];

static char g_name[64], g_friendly[96], g_ver[32], g_mac[20], g_btmac[20];
static u64 g_adverts, g_last_adv, g_scan_off, g_scan_try; /* scan_off: paused until */
static int g_hci = -1, g_dev, g_scanning, g_active = 1, g_state_sent = -1;
static u64 g_seen[256]; static u64 g_seen_t[256];

/* ------------------------------------------------------------------ API output */
static void client_drop(client_t *c, const char *why);
static void send_msg(client_t *c, int type, const buf_t *m)
{
    if (!c || c->fd < 0) return;
    size_t n = m ? m->n : 0;
    if (c->out.n + n > MAX_OUT) { if (type == 93) return; client_drop(c, "too slow"); return; }
    u8 z = 0; bput(&c->out, &z, 1); bvar(&c->out, n); bvar(&c->out, type);
    if (n) bput(&c->out, m->p, n);
}
static void flush(client_t *c)
{
    while (c->fd >= 0 && c->out.n) {
        ssize_t w = send(c->fd, c->out.p, c->out.n, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w < 0) { if (errno != EAGAIN && errno != EINTR) client_drop(c, strerror(errno)); return; }
        memmove(c->out.p, c->out.p + w, c->out.n - w); c->out.n -= w;
    }
}
static void send_free(client_t *only)
{
    buf_t m = {0}; int used = 0;
    for (int i = 0; i < MAX_CONN; i++) used += cn[i].st != C_FREE;
    pu(&m, 1, MAX_CONN - used); pu(&m, 2, MAX_CONN);
    for (int i = 0; i < MAX_CONN; i++) if (cn[i].st != C_FREE) { bvar(&m, 3 << 3); bvar(&m, cn[i].addr); }
    for (int i = 0; i < MAX_CLIENT; i++) if (cl[i].fd >= 0 && cl[i].freesub && (!only || only == &cl[i])) send_msg(&cl[i], 81, &m);
    free(m.p);
}
static void send_scanner(client_t *only)
{
    int st = g_scanning ? 2 : 0; /* IDLE 0, RUNNING 2 */
    buf_t m = {0}; pu(&m, 1, st); pu(&m, 2, g_active); pu(&m, 3, g_active);
    for (int i = 0; i < MAX_CLIENT; i++) if (cl[i].fd >= 0 && cl[i].sub && (!only || only == &cl[i])) send_msg(&cl[i], 126, &m);
    free(m.p); if (!only) g_state_sent = st;
}
static void send_conn(client_t *c, u64 a, int on, int mtu, int err)
{ buf_t m = {0}; pu(&m, 1, a); pu(&m, 2, on); pu(&m, 3, mtu); pi(&m, 4, err); send_msg(c, 69, &m); free(m.p); }
static void send_gerr(client_t *c, u64 a, int h, int err)
{ buf_t m = {0}; pu(&m, 1, a); pu(&m, 2, h); pi(&m, 3, err); send_msg(c, 82, &m); free(m.p); }
static void send_val(client_t *c, int type, u64 a, int h, const void *d, size_t n)
{ buf_t m = {0}; pu(&m, 1, a); pu(&m, 2, h); if (d) pb(&m, 3, d, n); send_msg(c, type, &m); free(m.p); }

/* ------------------------------------------------------------------ HCI scan */
#define BTPROTO_L2CAP 0
#define BTPROTO_HCI 1
struct sockaddr_hci_ { u16 family, dev, channel; };
struct hci_filter_ { u32 type_mask, event_mask[2]; u16 opcode; };
static int hci_cmd(u16 op, const void *d, u8 n)
{
    u8 b[260] = {1, op & 0xff, op >> 8, n}; if (n) memcpy(b + 4, d, n);
    return write(g_hci, b, 4 + n) == 4 + n ? 0 : -1;
}
static void hci_open(void)
{
    static u64 t; u64 n = now_ms();
    if (g_hci >= 0 || n - t < 3000) return;
    t = n;
    int s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, BTPROTO_HCI);
    if (s < 0) return;
    struct hci_filter_ f = {1u << 4, {1u << 0x0e | 1u << 0x0f, 1u << (0x3e - 32)}, 0};
    struct sockaddr_hci_ a = {AF_BLUETOOTH, g_dev, 0};
    if (setsockopt(s, 0, 2, &f, sizeof f) || bind(s, (void *)&a, sizeof a)) { close(s); return; }
    g_hci = s; g_scanning = 0;
}
static char g_why[64];
static void hci_lost(const char *w) { if (g_hci >= 0) { if (strcmp(g_why, w)) lg("adapter not usable: %s", w); snprintf(g_why, sizeof g_why, "%s", w); close(g_hci); g_hci = -1; } g_scanning = 0; }
static void scan_enable(int on) { u8 p[6] = {on}; if (hci_cmd(0x2042, p, 6)) hci_lost(strerror(errno)); }
static void scan_start(void)
{
    /* 1M PHY, 160 ms interval, 80 ms window: half the air time stays with Wi-Fi (one antenna) */
    u8 p[8] = {0, 0, 1, g_active, 0x00, 0x01, 0x80, 0x00};
    g_scan_try = now_ms();
    if (hci_cmd(0x2041, p, 8)) { hci_lost(strerror(errno)); return; }
    scan_enable(1);
}
static void scan_stop(int ms)
{
    u64 u = now_ms() + ms;
    if (u > g_scan_off) g_scan_off = u;
    if (g_hci >= 0 && g_scanning) { scan_enable(0); g_scanning = 0; }
}
static int have_sub(void) { for (int i = 0; i < MAX_CLIENT; i++) if (cl[i].fd >= 0 && cl[i].sub) return 1; return 0; }
static int connecting(void) { for (int i = 0; i < MAX_CONN; i++) if (cn[i].st == C_CONNECT) return 1; return 0; }

static buf_t g_batch; static int g_nbatch; static u64 g_batch_t;
static void batch_flush(void)
{
    if (!g_nbatch) return;
    for (int i = 0; i < MAX_CLIENT; i++) if (cl[i].fd >= 0 && cl[i].sub) send_msg(&cl[i], 93, &g_batch);
    g_batch.n = 0; g_nbatch = 0;
}
static u64 le_addr(const u8 *p) { u64 a = 0; for (int i = 5; i >= 0; i--) a = a << 8 | p[i]; return a; }
static void advert(u64 a, int type, int rssi, const u8 *d, size_t n)
{
    u64 t = now_ms(); int o = 0;
    g_adverts++; g_last_adv = t;
    for (int i = 0; i < 256; i++) { if (g_seen[i] == a) { o = i; break; } if (g_seen_t[i] < g_seen_t[o]) o = i; }
    g_seen[o] = a; g_seen_t[o] = t;
    buf_t m = {0}; pu(&m, 1, a); ps(&m, 2, rssi); pu(&m, 3, type & 1); pb(&m, 4, d, n);
    if (!g_nbatch) g_batch_t = t;
    pb(&g_batch, 1, m.p, m.n); free(m.p);
    if (++g_nbatch >= 16) batch_flush();
}
static void hci_event(const u8 *b, ssize_t n)
{
    if (n < 3 || b[0] != 4) return;
    const u8 *p = b + 3, *e = b + n;
    if (b[1] == 0x0e && n >= 7) {
        u16 op = p[1] | p[2] << 8;
        if (op == 0x2042 && g_scan_try) {
            u64 t = now_ms();
            if (t >= g_scan_off && !connecting() && t - g_scan_try < 2000) {
                if (!p[3]) { if (!g_scanning) g_last_adv = t; g_scanning = 1; g_why[0] = 0; }
                else { g_scanning = 0; g_scan_off = t + 3000; } /* the kernel is scanning itself: try again later */
            }
        }
        return;
    }
    if (b[1] != 0x3e || e - p < 2) return;
    int sub = *p++, cnt = *p++;
    if (sub == 0x0d) while (cnt-- > 0 && e - p >= 24) { /* extended reports (legacy adverts arrive here too) */
        int et = p[0] | p[1] << 8, len = p[23];
        if (e - p < 24 + len) return;
        if (p[2] != 0xff && !(et >> 5 & 3)) advert(le_addr(p + 3), p[2], (int8_t)p[13], p + 24, len);
        p += 24 + len;
    } else if (sub == 0x02) while (cnt-- > 0 && e - p >= 10) {
        int len = p[8];
        if (e - p < 10 + len) return;
        advert(le_addr(p + 2), p[1], (int8_t)p[9 + len], p + 9, len);
        p += 10 + len;
    }
}

/* ------------------------------------------------------------------ GATT client (ATT over L2CAP) */
struct sockaddr_l2_ { u16 family, psm; u8 bdaddr[6]; u16 cid; u8 type; };
static const u8 BASE[16] = {0xfb, 0x34, 0x9b, 0x5f, 0x80, 0, 0, 0x80, 0, 0x10, 0, 0, 0, 0, 0, 0}; /* little endian */
static void uuid_in(u8 *o, const u8 *p, int n) { if (n == 16) memcpy(o, p, 16); else { memcpy(o, BASE, 16); o[12] = p[0]; o[13] = p[1]; } }
static void uuid_out(buf_t *m, const u8 *u)
{
    u64 hi = 0, lo = 0;
    for (int i = 7; i >= 0; i--) { lo = lo << 8 | u[i]; hi = hi << 8 | u[8 + i]; }
    bvar(m, 1 << 3); bvar(m, hi); bvar(m, 1 << 3); bvar(m, lo);
}
static void op_pop(conn_t *k) { op_t *o = k->q; if (o) { k->q = o->next; free(o); } k->busy = 0; k->stage = 0; k->val.n = 0; }
static void disc_free(conn_t *k) { free(k->sv); free(k->ch); free(k->ds); k->sv = 0; k->ch = 0; k->ds = 0; k->nsv = k->nch = k->nds = 0; }
static void conn_close(conn_t *k, int err, int tell)
{
    if (k->st == C_FREE) return;
    lg("%012llx: closed (%d)", (unsigned long long)k->addr, err);
    client_t *c = k->c; u64 a = k->addr; int was = k->st;
    if (k->fd >= 0) close(k->fd);
    while (k->q) op_pop(k);
    disc_free(k); free(k->val.p);
    memset(k, 0, sizeof *k); k->fd = -1;
    if (was == C_CONNECT) g_scan_off = now_ms() + 300; /* let the kernel end its own scan */
    if (tell) send_conn(c, a, 0, 0, err);
    send_free(NULL);
}
static void att(conn_t *k, const void *d, size_t n)
{
    if (send(k->fd, d, n, MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)n) lg("%012llx: send: %s", (unsigned long long)k->addr, strerror(errno));
}
static void att_req(conn_t *k, const void *d, size_t n) { k->busy = 1; k->sent = now_ms(); att(k, d, n); }
static void req_range(conn_t *k, u8 op, u16 a, u16 b, int uuid)
{
    u8 r[7] = {op, a & 0xff, a >> 8, b & 0xff, b >> 8, uuid & 0xff, uuid >> 8};
    att_req(k, r, uuid ? 7 : 5);
}
static void services_send(conn_t *k)
{
    for (int s = 0; s < k->nsv; s++) {
        buf_t sv = {0}; uuid_out(&sv, k->sv[s].uuid); pu(&sv, 2, k->sv[s].start);
        for (int i = 0; i < k->nch; i++) if (k->ch[i].svc == s) {
            buf_t c = {0}; uuid_out(&c, k->ch[i].uuid); pu(&c, 2, k->ch[i].val); pu(&c, 3, k->ch[i].prop);
            for (int j = 0; j < k->nds; j++) if (k->ds[j].chr == i) {
                buf_t d = {0}; uuid_out(&d, k->ds[j].uuid); pu(&d, 2, k->ds[j].h);
                pb(&c, 4, d.p, d.n); free(d.p);
            }
            pb(&sv, 3, c.p, c.n); free(c.p);
        }
        buf_t m = {0}; pu(&m, 1, k->addr); pb(&m, 2, sv.p, sv.n); send_msg(k->c, 71, &m); free(m.p); free(sv.p);
    }
    buf_t m = {0}; pu(&m, 1, k->addr); send_msg(k->c, 72, &m); free(m.p);
    lg("%012llx: %d services, %d characteristics", (unsigned long long)k->addr, k->nsv, k->nch);
}
static u16 chr_end(conn_t *k, int i) { return i + 1 < k->nch && k->ch[i + 1].svc == k->ch[i].svc ? k->ch[i + 1].decl - 1 : k->sv[k->ch[i].svc].end; }
/* service discovery: stage 0 services, 1 characteristics of service si, 2 descriptors of characteristic ci */
static void disc_next(conn_t *k)
{
    if (k->stage == 1) {
        while (k->si < k->nsv && (!k->from || k->from > k->sv[k->si].end)) { k->si++; if (k->si < k->nsv) k->from = k->sv[k->si].start; }
        if (k->si < k->nsv) { req_range(k, 0x08, k->from, k->sv[k->si].end, 0x2803); return; }
        k->stage = 2; k->ci = 0; k->from = k->nch ? k->ch[0].val + 1 : 0;
    }
    if (k->stage == 2) {
        while (k->ci < k->nch && (!k->from || k->from > chr_end(k, k->ci))) { k->ci++; if (k->ci < k->nch) k->from = k->ch[k->ci].val + 1; }
        if (k->ci < k->nch) { req_range(k, 0x04, k->from, chr_end(k, k->ci), 0); return; }
        services_send(k); disc_free(k); op_pop(k);
    }
}
static void op_run(conn_t *k)
{
    while (k->st == C_READY && !k->busy && k->q) {
        op_t *o = k->q;
        if (o->type == OP_READ) { u8 r[3] = {0x0a, o->handle & 0xff, o->handle >> 8}; k->val.n = 0; att_req(k, r, 3); }
        else if (o->type == OP_WRITE) {
            u8 r[520] = {0x12, o->handle & 0xff, o->handle >> 8};
            if (o->n + 3 > k->mtu) { send_gerr(k->c, k->addr, o->handle, 0x0d); op_pop(k); continue; }
            memcpy(r + 3, o->d, o->n); att_req(k, r, 3 + o->n);
        } else { disc_free(k); k->stage = 0; k->si = 0; req_range(k, 0x10, 1, 0xffff, 0x2800); }
    }
}
static void op_add(conn_t *k, int type, int h, const u8 *d, size_t n)
{
    op_t *o = calloc(1, sizeof *o + n + 1), **t = &k->q;
    if (!o) return;
    o->type = type; o->handle = h; o->n = n; if (n) memcpy(o->d, d, n);
    while (*t) t = &(*t)->next;
    *t = o; op_run(k);
}
static void conn_up(conn_t *k)
{
    k->st = C_READY; k->busy = 0;
    lg("%012llx: connected, MTU %d, %llu ms", (unsigned long long)k->addr, k->mtu, (unsigned long long)(now_ms() - k->since));
    send_conn(k->c, k->addr, 1, k->mtu, 0); op_run(k);
}
#define GROW(a, n) do { void *_p = realloc(a, ((n) + 1) * sizeof *(a)); if (!_p) { lg("out of memory"); exit(1); } a = _p; } while (0)
static void att_rx(conn_t *k, const u8 *b, int n)
{
    if (n < 1) return;
    op_t *o = k->q;
    switch (b[0]) {
    case 0x1b: case 0x1d: /* notification, indication */
        if (n >= 3) send_val(k->c, 79, k->addr, b[1] | b[2] << 8, b + 3, n - 3);
        if (b[0] == 0x1d) { u8 r = 0x1e; att(k, &r, 1); }
        return;
    case 0x02: { u8 r[3] = {0x03, 517 & 0xff, 517 >> 8}; att(k, r, 3); return; }
    case 0x52: case 0xd2: case 0x1e: return;
    case 0x04: case 0x06: case 0x08: case 0x0a: case 0x0c: case 0x0e: case 0x10: case 0x12: case 0x16: case 0x18: case 0x20: {
        u8 r[5] = {0x01, b[0], n > 2 ? b[1] : 0, n > 2 ? b[2] : 0, 0x0a}; att(k, r, 5); return; } /* we have no attributes */
    }
    if (!k->busy) return;
    if (k->st == C_MTU) { /* response, or an error from a device that keeps 23 */
        if (b[0] == 0x03 && n >= 3) { int m = b[1] | b[2] << 8; k->mtu = m < 23 ? 23 : m > 517 ? 517 : m; }
        conn_up(k); return;
    }
    if (!o) { k->busy = 0; return; }
    int err = b[0] == 0x01 && n >= 5 ? b[4] : 0;
    if (o->type == OP_WRITE) {
        if (err) send_gerr(k->c, k->addr, o->handle, err); else if (b[0] == 0x13) send_val(k->c, 83, k->addr, o->handle, NULL, 0); else return;
        op_pop(k);
    } else if (o->type == OP_READ) {
        if (err && !k->val.n) { send_gerr(k->c, k->addr, o->handle, err); op_pop(k); }
        else {
            if (!err) { if (b[0] != 0x0b && b[0] != 0x0d) return; bput(&k->val, b + 1, n - 1); }
            if (!err && n == k->mtu && k->val.n < 512) { /* more to come: read blob */
                u16 off = k->val.n; u8 r[5] = {0x0c, o->handle & 0xff, o->handle >> 8, off & 0xff, off >> 8}; att_req(k, r, 5); return;
            }
            send_val(k->c, 74, k->addr, o->handle, k->val.p ? (void *)k->val.p : "", k->val.n); op_pop(k);
        }
    } else { /* discovery; an error ends the current range */
        if (k->stage == 0) {
            u16 last = 0;
            if (!err) {
                int l = n > 1 ? b[1] : 0;
                if (b[0] != 0x11 || (l != 6 && l != 20)) return;
                for (int i = 2; i + l <= n; i += l) {
                    GROW(k->sv, k->nsv); svc_t *s = &k->sv[k->nsv++];
                    s->start = b[i] | b[i + 1] << 8; s->end = last = b[i + 2] | b[i + 3] << 8; uuid_in(s->uuid, b + i + 4, l - 4);
                }
            } else if (err != 0x0a) { send_gerr(k->c, k->addr, 0, err); op_pop(k); op_run(k); return; }
            if (last && last != 0xffff) { req_range(k, 0x10, last + 1, 0xffff, 0x2800); return; }
            k->stage = 1; k->si = 0; k->from = k->nsv ? k->sv[0].start : 0;
        } else if (k->stage == 1) {
            u16 last = 0;
            if (!err) {
                int l = n > 1 ? b[1] : 0;
                if (b[0] != 0x09 || (l != 7 && l != 21)) return;
                for (int i = 2; i + l <= n; i += l) {
                    GROW(k->ch, k->nch); chr_t *c = &k->ch[k->nch++];
                    c->decl = last = b[i] | b[i + 1] << 8; c->prop = b[i + 2]; c->val = b[i + 3] | b[i + 4] << 8; c->svc = k->si;
                    uuid_in(c->uuid, b + i + 5, l - 5);
                }
            }
            k->from = last && last < k->sv[k->si].end ? last + 1 : 0;
        } else {
            u16 last = 0;
            if (!err) {
                int l = n > 1 && b[1] == 1 ? 4 : 18;
                if (b[0] != 0x05) return;
                for (int i = 2; i + l <= n; i += l) {
                    GROW(k->ds, k->nds); dsc_t *d = &k->ds[k->nds++];
                    d->h = last = b[i] | b[i + 1] << 8; d->chr = k->ci; uuid_in(d->uuid, b + i + 2, l - 2);
                }
            }
            k->from = last && last < chr_end(k, k->ci) ? last + 1 : 0;
        }
        disc_next(k);
    }
    op_run(k);
}
/* one connection attempt at a time: the kernel scans for the device first, so ours stops */
static void conn_begin(conn_t *k)
{
    struct sockaddr_l2_ me = {AF_BLUETOOTH, 0, {0}, 4, 1}, to = {AF_BLUETOOTH, 0, {0}, 4, k->atype ? 2 : 1};
    for (int i = 0; i < 6; i++) to.bdaddr[i] = k->addr >> (8 * i);
    k->fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, BTPROTO_L2CAP);
    u8 sec[2] = {1, 0}; /* BT_SECURITY_LOW */
    k->st = C_CONNECT; k->since = now_ms();
    if (k->fd < 0 || bind(k->fd, (void *)&me, sizeof me) || setsockopt(k->fd, 274, 4, sec, 2)) { lg("l2cap: %s", strerror(errno)); conn_close(k, 0x85, 1); return; }
    if (connect(k->fd, (void *)&to, sizeof to) && errno != EINPROGRESS) { lg("%012llx: connect: %s", (unsigned long long)k->addr, strerror(errno)); conn_close(k, 0x85, 1); }
}
static conn_t *conn_of(client_t *c, u64 a) { for (int i = 0; i < MAX_CONN; i++) if (cn[i].st != C_FREE && cn[i].addr == a && (!c || cn[i].c == c)) return &cn[i]; return NULL; }
static void device_req(client_t *c, req_t *r)
{
    u64 a = r->v[1]; conn_t *k = conn_of(NULL, a);
    switch (r->v[2]) {
    case 0: case 4: case 5:
        if (k) { if (k->c == c && k->st == C_READY) send_conn(c, a, 1, k->mtu, 0); else if (k->c != c) send_conn(c, a, 0, 0, 0x85); return; }
        for (int i = 0; i < MAX_CONN && !k; i++) if (cn[i].st == C_FREE) k = &cn[i];
        if (!k) { send_conn(c, a, 0, 0, 0x85); return; }
        k->st = C_WAIT; k->fd = -1; k->c = c; k->addr = a; k->atype = r->v[4] & 1; k->mtu = 23; k->since = now_ms();
        lg("%012llx: connect asked for (%s)", (unsigned long long)a, k->atype ? "random" : "public");
        send_free(NULL); break;
    case 1: if (k && k->c == c) conn_close(k, 0x16, 1); else send_conn(c, a, 0, 0, 0); break;
    case 6: { buf_t m = {0}; pu(&m, 1, a); pu(&m, 2, 1); send_msg(c, 88, &m); free(m.p); break; }
    case 2: { buf_t m = {0}; pu(&m, 1, a); pi(&m, 3, 6); send_msg(c, 85, &m); free(m.p); break; }  /* pairing: not supported */
    case 3: { buf_t m = {0}; pu(&m, 1, a); pi(&m, 3, 6); send_msg(c, 86, &m); free(m.p); break; }
    }
}

/* ------------------------------------------------------------------ API input */
static void device_info(client_t *c)
{
    buf_t m = {0};
    pstr(&m, 2, g_name); pstr(&m, 3, g_mac); pstr(&m, 4, "2026.12.0"); pstr(&m, 5, __DATE__ ", " __TIME__);
    pstr(&m, 6, "Air Monitor 2"); pstr(&m, 8, "robolegion.qingping-air-monitor-2"); pstr(&m, 9, g_ver);
    pu(&m, 11, 5); pu(&m, 15, FEATURES); pstr(&m, 12, "Qingping"); pstr(&m, 13, g_friendly); pstr(&m, 18, g_btmac);
    send_msg(c, 10, &m); free(m.p);
}
static void message(client_t *c, int type, const u8 *p, size_t n)
{
    req_t r; conn_t *k;
    if (!parse(p, n, &r)) { client_drop(c, "bad message"); return; }
    if (type >= 70 && type <= 78) {
        u64 a = r.v[1]; int h = r.v[2];
        k = conn_of(c, a);
        if (!k || k->st != C_READY) { send_gerr(c, a, h, 0x85); return; }
        switch (type) {
        case 70: op_add(k, OP_SERVICES, 0, NULL, 0); return;
        case 73: case 76: op_add(k, OP_READ, h, NULL, 0); return;
        case 75: if (!r.v[3]) { /* write without response: goes out at once */
                u8 b[520] = {0x52, h & 0xff, h >> 8};
                if (r.dn + 3 > k->mtu) { send_gerr(c, a, h, 0x0d); return; }
                if (r.dn) memcpy(b + 3, r.d, r.dn);
                att(k, b, 3 + r.dn); return;
            } /* fall through */
        case 77: op_add(k, OP_WRITE, h, r.d, r.dn); return;
        case 78: send_val(c, 84, a, h, NULL, 0); return; /* the client writes the CCCD itself */
        }
        return;
    }
    switch (type) {
    case 1: {
        buf_t m = {0}; size_t i = 0;
        for (; i < r.dn && i < sizeof c->info - 1; i++) c->info[i] = r.d[i] < 32 || r.d[i] > 126 || strchr("\"\\", r.d[i]) ? '_' : r.d[i];
        c->info[i] = 0; c->hello = 1; lg("client %s: %s", c->peer, c->info);
        pu(&m, 1, 1); pu(&m, 2, 10); pstr(&m, 3, "qingping-air-monitor-2 btproxy"); pstr(&m, 4, g_name); send_msg(c, 2, &m); free(m.p); break; }
    case 3: send_msg(c, 4, NULL); break;
    case 5: send_msg(c, 6, NULL); flush(c); client_drop(c, "goodbye"); break;
    case 7: send_msg(c, 8, NULL); break;
    case 9: device_info(c); break;
    case 11: send_msg(c, 19, NULL); break;
    case 66: c->sub = 1; send_scanner(c); break;
    case 87: c->sub = 0; break;
    case 80: c->freesub = 1; send_free(c); break;
    case 68: device_req(c, &r); break;
    case 127: if (g_active != (int)(r.v[1] & 1)) { g_active = r.v[1] & 1; lg("scan mode: %s", g_active ? "active" : "passive"); scan_stop(100); } send_scanner(NULL); break;
    }
}
static void client_drop(client_t *c, const char *why)
{
    if (c->fd < 0) return;
    lg("client %s gone: %s", c->peer, why);
    close(c->fd); c->fd = -1;
    for (int i = 0; i < MAX_CONN; i++) if (cn[i].st != C_FREE && cn[i].c == c) conn_close(&cn[i], 0x16, 0);
    free(c->in.p); free(c->out.p); memset(c, 0, sizeof *c); c->fd = -1;
}
static void client_rx(client_t *c)
{
    u8 b[4096]; ssize_t n = recv(c->fd, b, sizeof b, MSG_DONTWAIT);
    if (n <= 0) { if (!n || (errno != EAGAIN && errno != EINTR)) client_drop(c, n ? strerror(errno) : "closed"); return; }
    bput(&c->in, b, n);
    size_t off = 0;
    while (c->fd >= 0 && off < c->in.n) {
        const u8 *p = c->in.p + off, *e = c->in.p + c->in.n; u64 len, type;
        if (*p) { client_drop(c, "asks for encryption, not supported"); return; }
        p++;
        if (!gvar(&p, e, &len) || !gvar(&p, e, &type)) { if (e - (c->in.p + off) > 20) client_drop(c, "bad frame"); break; }
        if (len > MAX_FRAME) { client_drop(c, "frame too large"); return; }
        if ((u64)(e - p) < len) break;
        message(c, type, p, len);
        if (c->fd < 0) return;
        off = p + len - c->in.p;
    }
    if (c->fd >= 0 && off) { memmove(c->in.p, c->in.p + off, c->in.n - off); c->in.n -= off; }
}

/* ------------------------------------------------------------------ identity, status */
static void rd(const char *p, char *o, size_t n) { FILE *f = fopen(p, "r"); *o = 0; if (f) { if (fgets(o, n, f)) o[strcspn(o, "\r\n")] = 0; fclose(f); } }
static void identity(void)
{
    const char *e;
    rd("/sys/class/net/wlan0/address", g_mac, sizeof g_mac);
    for (char *p = g_mac; *p; p++) if (*p >= 'a' && *p <= 'f') *p -= 32;
    struct { u16 dev; char name[8]; u8 ba[6]; u8 rest[200]; } di = {0};
    int s = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (s >= 0) { if (!ioctl(s, _IOR('H', 211, int), &di)) snprintf(g_btmac, sizeof g_btmac, "%02X:%02X:%02X:%02X:%02X:%02X", di.ba[5], di.ba[4], di.ba[3], di.ba[2], di.ba[1], di.ba[0]); close(s); }
    if ((e = getenv("BTPROXY_NAME")) && *e) snprintf(g_name, sizeof g_name, "%s", e); else gethostname(g_name, sizeof g_name - 1);
    snprintf(g_friendly, sizeof g_friendly, "%s", (e = getenv("BTPROXY_FRIENDLY")) && *e ? e : "Air Monitor 2");
    snprintf(g_ver, sizeof g_ver, "%s", (e = getenv("BTPROXY_VERSION")) && *e ? e : "dev");
}
static void status(void)
{
    static u64 t, last; u64 n = now_ms(); int dev = 0, cnt = 0, used = 0; const char *who = "";
    if (n - t < 2000) return;
    for (int i = 0; i < 256; i++) dev += g_seen[i] && n - g_seen_t[i] < 60000;
    for (int i = 0; i < MAX_CLIENT; i++) if (cl[i].fd >= 0 && cl[i].hello) { cnt++; if (!*who || cl[i].sub) who = cl[i].info; }
    for (int i = 0; i < MAX_CONN; i++) used += cn[i].st == C_READY;
    FILE *f = fopen("/run/qpam/btproxy.json.tmp", "w");
    if (f) {
        fprintf(f, "{\"adapter\":%d,\"scanning\":%d,\"clients\":%d,\"client\":\"%s\",\"devices\":%d,\"rate\":%.1f,\"connections\":%d,\"max\":%d}\n",
                g_hci >= 0, g_scanning, cnt, who, dev, t ? (g_adverts - last) * 1000.0 / (n - t) : 0, used, MAX_CONN);
        fclose(f); rename("/run/qpam/btproxy.json.tmp", "/run/qpam/btproxy.json");
    }
    t = n; last = g_adverts;
}
#define MD_TYPE "_esphomelib._tcp.local"      /* found by Home Assistant's ESPHome integration */
#define MD_PORT PORT
#define MD_INST g_name
#define MD_HOST g_name
#define MD_IFENV "BTPROXY_IF"
#include "mdns.inc.c"
static void md_txts(buf_t *d)
{
    char mac[16] = "";
    for (const char *p = g_mac; *p && strlen(mac) < 12; p++) if (*p != ':') { size_t n = strlen(mac); mac[n] = *p | (*p > '9' ? 0x20 : 0); mac[n + 1] = 0; }
    md_txt(d, "friendly_name", g_friendly); md_txt(d, "version", "2026.12.0"); md_txt(d, "mac", mac); md_txt(d, "network", "wifi");
    md_txt(d, "project_name", "robolegion.qingping-air-monitor-2"); md_txt(d, "project_version", g_ver);
}
static void on_sig(int s) { if (s == SIGUSR1) g_pause = 1; else g_stop = 1; }

int main(void)
{
    struct sigaction sa = {.sa_handler = on_sig};
    sigaction(SIGUSR1, &sa, 0); sigaction(SIGTERM, &sa, 0); sigaction(SIGINT, &sa, 0); signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < MAX_CLIENT; i++) cl[i].fd = -1;
    for (int i = 0; i < MAX_CONN; i++) cn[i].fd = -1;
    identity();
    int ls = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), on = 1, off = 0;
    struct sockaddr_in6 a = {.sin6_family = AF_INET6, .sin6_port = htons(PORT)};
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on); setsockopt(ls, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
    if (ls < 0 || bind(ls, (void *)&a, sizeof a) || listen(ls, 4)) { lg("port %d: %s", PORT, strerror(errno)); return 1; }
    lg("btproxy %s: %s (%s), Bluetooth %s, port %d", g_ver, g_name, g_mac, g_btmac, PORT);

    while (!g_stop) {
        u64 t = now_ms();
        if (g_pause) { g_pause = 0; lg("scan paused for the settings page"); scan_stop(14000); }
        hci_open();
        /* connections waiting for their turn */
        int busy = connecting();
        for (int i = 0; i < MAX_CONN && !busy && g_hci >= 0; i++) if (cn[i].st == C_WAIT) {
            if (g_scanning) { scan_stop(300); break; }
            conn_begin(&cn[i]); busy = connecting();
        }
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *k = &cn[i];
            if (k->st == C_CONNECT && t - k->since > 20000 && t > k->since) { lg("%012llx: no answer in 20 s", (unsigned long long)k->addr); conn_close(k, 0x3e, 1); }
            else if (k->st == C_WAIT && t > k->since && t - k->since > 45000) conn_close(k, 0x3e, 1);
            else if (k->st >= C_MTU && k->busy && t > k->sent && t - k->sent > 30000) { lg("%012llx: ATT timeout", (unsigned long long)k->addr); conn_close(k, 0x08, 1); }
        }
        /* scan while someone listens */
        if (g_hci >= 0) {
            if (!have_sub()) { if (g_scanning) scan_stop(0); }
            else if (!busy && t >= g_scan_off && !g_scanning && t - g_scan_try > 1000) scan_start();
            else if (g_scanning && t > g_last_adv && t - g_last_adv > 30000) { lg("no adverts for 30 s: scan restart"); scan_stop(500); g_last_adv = t; }
        }
        if (g_state_sent != (g_scanning ? 2 : 0) && !(busy || t < g_scan_off)) send_scanner(NULL);
        if (g_nbatch && t - g_batch_t >= 100) batch_flush();
        status();
        md_tick(t);

        struct pollfd pf[3 + MAX_CLIENT + MAX_CONN]; int np = 0;
        pf[np++] = (struct pollfd){ls, POLLIN, 0};
        pf[np++] = (struct pollfd){g_hci, POLLIN, 0};
        for (int i = 0; i < MAX_CLIENT; i++) { if (cl[i].fd >= 0) flush(&cl[i]); pf[np++] = (struct pollfd){cl[i].fd, POLLIN | (cl[i].fd >= 0 && cl[i].out.n ? POLLOUT : 0), 0}; }
        for (int i = 0; i < MAX_CONN; i++) pf[np++] = (struct pollfd){cn[i].fd, cn[i].st == C_CONNECT ? POLLOUT : POLLIN, 0};
        pf[np++] = (struct pollfd){md_fd, POLLIN, 0};
        if (poll(pf, np, g_nbatch ? 50 : have_sub() || busy ? 250 : 1000) < 0) continue;

        if (pf[np - 1].revents) md_rx();
        if (pf[1].revents & (POLLERR | POLLHUP | POLLNVAL)) hci_lost("closed");
        else if (pf[1].revents) for (int j = 0; j < 64; j++) {
            u8 b[300]; ssize_t n = read(g_hci, b, sizeof b);
            if (n < 0) { if (errno != EAGAIN && errno != EINTR) hci_lost(strerror(errno)); break; }
            hci_event(b, n);
        }
        for (int i = 0; i < MAX_CONN; i++) {
            conn_t *k = &cn[i]; int fd = pf[2 + MAX_CLIENT + i].fd;
            if (!pf[2 + MAX_CLIENT + i].revents || k->fd != fd || k->st == C_FREE) continue;
            int e = 0; socklen_t el = sizeof e; getsockopt(k->fd, SOL_SOCKET, SO_ERROR, &e, &el);
            if (k->st == C_CONNECT) {
                if (e) { lg("%012llx: connect: %s", (unsigned long long)k->addr, strerror(e)); conn_close(k, 0x3e, 1); continue; }
                g_scan_off = now_ms() + 300; k->st = C_MTU;
                u8 r[3] = {0x02, 517 & 0xff, 517 >> 8}; att_req(k, r, 3); continue;
            }
            u8 b[600]; ssize_t n = recv(k->fd, b, sizeof b, MSG_DONTWAIT);
            if (n > 0) att_rx(k, b, n);
            else if (!n || (errno != EAGAIN && errno != EINTR)) conn_close(k, errno == ETIMEDOUT || e == ETIMEDOUT ? 0x08 : 0x13, 1);
        }
        for (int i = 0; i < MAX_CLIENT; i++) if (cl[i].fd >= 0 && cl[i].fd == pf[2 + i].fd && pf[2 + i].revents & (POLLIN | POLLERR | POLLHUP)) client_rx(&cl[i]);
        if (pf[0].revents) {
            struct sockaddr_in6 pa; socklen_t l = sizeof pa; int fd = accept4(ls, (void *)&pa, &l, SOCK_CLOEXEC | SOCK_NONBLOCK), i;
            for (i = 0; fd >= 0 && i < MAX_CLIENT && cl[i].fd >= 0; i++);
            if (fd >= 0 && i == MAX_CLIENT) close(fd);
            else if (fd >= 0) {
                int v = 30; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on); setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
                setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &v, sizeof v); v = 10; setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &v, sizeof v);
                cl[i].fd = fd; inet_ntop(AF_INET6, &pa.sin6_addr, cl[i].peer, sizeof cl[i].peer);
            }
        }
    }
    for (int i = 0; i < MAX_CLIENT; i++) client_drop(&cl[i], "stopping");
    md_send(1);
    if (g_hci >= 0 && g_scanning) scan_enable(0);
    unlink("/run/qpam/btproxy.json");
    return 0;
}
