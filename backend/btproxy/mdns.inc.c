/*
 * mdns.inc.c: announces the proxy as an ESPHome device, <name>._esphomelib._tcp.local, so Home
 * Assistant finds it, and finds it again after a restart or an address change. Own host name with
 * an IPv4 address only: Home Assistant stores the address it is given, and one running in a
 * container often has no way to reach an IPv6 one. systemd-resolved keeps answering for the
 * monitor's host name; both listen on 5353.
 */
#include <net/if.h>

#define MD_TYPE "_esphomelib._tcp.local"
static int md_fd = -1, md_say, md_due;     /* md_say: announcements left, md_due: a question to answer */
static struct in_addr md_ip;
static u64 md_sent, md_check;

static void md_name(buf_t *b, const char *s)
{
    while (*s) { u8 n = strcspn(s, "."); bput(b, &n, 1); bput(b, s, n); s += n; if (*s) s++; }
    bput(b, "", 1);
}
static void md16(buf_t *b, unsigned v) { u8 t[2] = {v >> 8, v}; bput(b, t, 2); }
static void md_rr(buf_t *b, const char *name, int type, int cls, u32 ttl, const buf_t *d)
{
    md_name(b, name); md16(b, type); md16(b, cls); md16(b, ttl >> 16); md16(b, ttl & 0xffff);
    md16(b, d->n); bput(b, d->p, d->n);
}
static void md_txt(buf_t *b, const char *k, const char *v)
{
    char s[256]; u8 n = snprintf(s, 200, "%s=%s", k, v) < 200 ? strlen(s) : 199;
    bput(b, &n, 1); bput(b, s, n);
}
static void md_send(int bye)
{
    char inst[128], host[96], mac[16] = ""; buf_t b = {0}, d = {0};
    if (md_fd < 0 || !md_ip.s_addr) return;
    snprintf(inst, sizeof inst, "%s." MD_TYPE, g_name); snprintf(host, sizeof host, "%s.local", g_name);
    for (const char *p = g_mac; *p && strlen(mac) < 12; p++) if (*p != ':') { size_t n = strlen(mac); mac[n] = *p | (*p > '9' ? 0x20 : 0); mac[n + 1] = 0; }
    md16(&b, 0); md16(&b, 0x8400); md16(&b, 0); md16(&b, 4); md16(&b, 0); md16(&b, 0);
    md_name(&d, inst); md_rr(&b, MD_TYPE, 12, 1, bye ? 0 : 4500, &d); d.n = 0;
    md16(&d, 0); md16(&d, 0); md16(&d, PORT); md_name(&d, host); md_rr(&b, inst, 33, 0x8001, bye ? 0 : 120, &d); d.n = 0;
    md_txt(&d, "friendly_name", g_friendly); md_txt(&d, "version", "2026.12.0"); md_txt(&d, "mac", mac); md_txt(&d, "network", "wifi");
    md_txt(&d, "project_name", "robolegion.qingping-air-monitor-2"); md_txt(&d, "project_version", g_ver);
    md_rr(&b, inst, 16, 0x8001, bye ? 0 : 4500, &d); d.n = 0;
    bput(&d, &md_ip, 4); md_rr(&b, host, 1, 0x8001, bye ? 0 : 120, &d);
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(5353), .sin_addr.s_addr = inet_addr("224.0.0.251")};
    if (sendto(md_fd, b.p, b.n, MSG_DONTWAIT, (void *)&to, sizeof to) < 0) lg("mdns: %s", strerror(errno));
    free(b.p); free(d.p); md_sent = now_ms(); md_due = 0;
}
/* a name in a packet, dotted; returns the offset behind it, or -1 */
static int md_get(const u8 *p, int n, int o, char *out, int len)
{
    int end = -1, k = 0;
    for (int hops = 0; o < n && hops < 40; hops++) {
        int c = p[o];
        if (!c) { out[k ? k - 1 : 0] = 0; return end < 0 ? o + 1 : end; }
        if (c >= 0xc0) { if (o + 1 >= n) return -1; if (end < 0) end = o + 2; o = (c & 0x3f) << 8 | p[o + 1]; continue; }
        if (c > 63 || o + 1 + c > n || k + c + 2 > len) return -1;
        memcpy(out + k, p + o + 1, c); k += c; out[k++] = '.'; o += c + 1;
    }
    return -1;
}
static void md_rx(void)
{
    u8 p[1500]; ssize_t n; char inst[128], host[96], q[260];
    snprintf(inst, sizeof inst, "%s." MD_TYPE, g_name); snprintf(host, sizeof host, "%s.local", g_name);
    while ((n = recv(md_fd, p, sizeof p, MSG_DONTWAIT)) >= 0) {
        if (n < 12 || p[2] & 0x80) continue;
        for (int o = 12, i = p[4] << 8 | p[5]; i > 0; i--) {
            if ((o = md_get(p, n, o, q, sizeof q)) < 0 || (o += 4) > n) break;
            if (!strcasecmp(q, MD_TYPE) || !strcasecmp(q, inst) || !strcasecmp(q, host)) md_due = 1;
        }
    }
}
static void md_tick(u64 t)
{
    if (!md_check || t - md_check >= 3000) {
        struct ifreq r = {0}; int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0); struct in_addr ip = {0};
        const char *ifn = getenv("BTPROXY_IF"); snprintf(r.ifr_name, IFNAMSIZ, "%s", ifn ? ifn : "wlan0");
        if (!ioctl(s, SIOCGIFADDR, &r)) ip = ((struct sockaddr_in *)&r.ifr_addr)->sin_addr;
        close(s); md_check = t;
        if (ip.s_addr != md_ip.s_addr) {
            if (md_fd >= 0) close(md_fd);
            md_fd = -1; md_ip = ip;
            if (ip.s_addr) {
                struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(5353), .sin_addr.s_addr = inet_addr("224.0.0.251")};
                struct ip_mreq m = {.imr_multiaddr = a.sin_addr, .imr_interface = ip}; int on = 1; u8 ttl = 255;
                md_fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
                setsockopt(md_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
                setsockopt(md_fd, IPPROTO_IP, IP_MULTICAST_IF, &ip, sizeof ip); setsockopt(md_fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, 1);
                if (bind(md_fd, (void *)&a, sizeof a) || setsockopt(md_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m)) {
                    lg("mdns: %s", strerror(errno)); close(md_fd); md_fd = -1; md_ip.s_addr = 0;   /* tried again in 3 s */
                } else { md_say = 3; md_sent = 0; lg("announced as %s.local, %s", g_name, inet_ntoa(ip)); }
            }
        }
    }
    if ((md_say || md_due) && (!md_sent || t - md_sent >= 1000)) { if (md_say) md_say--; md_send(0); }
}
