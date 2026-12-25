/*
 * /api/about: hardware + software facts for Settings > About, as
 * {"sections":[{"title":..,"rows":[[label,value],..]},..]}. Read fresh on every call
 * (cheap sysfs/proc reads), so free RAM, storage, temperature and uptime stay current.
 */
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <net/if.h>

static int slurp(const char *path, char *buf, int len)
{
    FILE *f = fopen(path, "r");
    if (!f) { buf[0] = 0; return -1; }
    int n = (int)fread(buf, 1, len - 1, f);
    fclose(f);
    buf[n < 0 ? 0 : n] = 0;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' ' || buf[n - 1] == 0)) buf[--n] = 0;
    return n;
}
static long long slurp_ll(const char *path)
{
    char b[64];
    return slurp(path, b, sizeof(b)) > 0 ? atoll(b) : -1;
}
static long long meminfo_kb(const char *key)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[128];
    long long v = -1;
    size_t kl = strlen(key);
    while (f && fgets(line, sizeof(line), f))
        if (!strncmp(line, key, kl) && line[kl] == ':') { v = atoll(line + kl + 1); break; }
    if (f) fclose(f);
    return v;
}
static void human(char *out, size_t len, double bytes)
{
    if (bytes >= 1e9) snprintf(out, len, "%.1f GB", bytes / 1e9);
    else snprintf(out, len, "%.0f MB", bytes / 1e6);
}
/* Bluetooth address via HCIGETDEVINFO (struct hci_dev_info: dev_id u16, name[8], bdaddr[6] LSB first) */
static int bt_addr(char *out, size_t len)
{
    int s = socket(31 /* AF_BLUETOOTH */, SOCK_RAW | SOCK_CLOEXEC, 1 /* BTPROTO_HCI */);
    if (s < 0) return -1;
    unsigned char di[128] = {0};   /* dev_id 0 = hci0 */
    int r = ioctl(s, _IOR('H', 211, int), di);
    close(s);
    if (r < 0) return -1;
    const unsigned char *a = di + 10;
    snprintf(out, len, "%02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4], a[3], a[2], a[1], a[0]);
    return 0;
}
/* top bar icon: 0 off, 1 on, 2 the proxy is serving Home Assistant, 3 a device is connected */
static int bt_state(void)
{
    int s = socket(31, SOCK_RAW | SOCK_CLOEXEC, 1);
    if (s < 0) return 0;
    unsigned char di[128] = {0};
    int up = ioctl(s, _IOR('H', 211, int), di) >= 0 && (di[16] & 1);   /* flags, bit 0 = HCI_UP */
    /* HCIGETCONNLIST: u16 dev_id, u16 conn_num (in: room, out: links), 16 bytes per link */
    union { unsigned short h[2]; unsigned char b[4 + 16 * 8]; } cl = { .h = { 0, 8 } };
    int links = up && ioctl(s, _IOR('H', 212, int), &cl) >= 0 ? cl.h[1] : 0;
    close(s);
    if (!up) return 0;
    if (links) return 3;
    char j[256];
    if (slurp("/run/qpam/btproxy.json", j, sizeof j) > 0) {
        char *c = strstr(j, "\"clients\":");
        if (c && atoi(c + 10) > 0) return 2;
    }
    return 1;
}
static int if_ipv4(const char *ifn, char *out, size_t len)
{
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifn);
    int r = s < 0 ? -1 : ioctl(s, SIOCGIFADDR, &ifr);
    if (s >= 0) close(s);
    if (r < 0) return -1;
    inet_ntop(AF_INET, &((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr, out, len);
    return 0;
}

static int ab_rows;
static void ab_section(buf_t *b, const char *title, int first)
{
    char t[128];
    jesc(t, sizeof(t), title);
    bprintf(b, "%s{\"title\":\"%s\",\"rows\":[", first ? "" : "]},", t);
    ab_rows = 0;
}
static void ab_row(buf_t *b, const char *label, const char *fmt, ...)
{
    char v[256], lv[512], ll[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(v, sizeof(v), fmt, ap);
    va_end(ap);
    if (!v[0]) return;
    jesc(ll, sizeof(ll), label);
    jesc(lv, sizeof(lv), v);
    bprintf(b, "%s[\"%s\",\"%s\"]", ab_rows++ ? "," : "", ll, lv);
}

static void api_about(buf_t *b)
{
    char s[256], t[256], u[64];
    long long v;
    bprintf(b, "{\"sections\":[");

    ab_section(b, "Device", 1);
    slurp("/proc/device-tree/model", s, sizeof(s));
    ab_row(b, "Model", "%s", s[0] ? s : "Qingping Air Monitor 2");
    slurp("/proc/device-tree/serial-number", s, sizeof(s));
    ab_row(b, "Serial number", "%s", s);
    gethostname(s, sizeof(s));
    ab_row(b, "Device name", "%s", s);

    ab_section(b, "Hardware", 0);
    v = slurp_ll("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq");
    ab_row(b, "Chip", "Rockchip PX30 (RK3326)");
    ab_row(b, "CPU", "%ld \xC3\x97 Cortex-A35, up to %.2f GHz", sysconf(_SC_NPROCESSORS_CONF), v > 0 ? v / 1e6 : 0);
    v = slurp_ll("/sys/class/devfreq/ff400000.gpu/cur_freq");
    ab_row(b, "GPU", "Mali-G31 MP2, %lld MHz", v > 0 ? v / 1000000 : 0);
    long long tot = meminfo_kb("MemTotal"), avail = meminfo_kb("MemAvailable");
    human(s, sizeof(s), tot * 1024.0);
    human(t, sizeof(t), avail * 1024.0);
    v = slurp_ll("/sys/class/devfreq/dmc/cur_freq");
    ab_row(b, "RAM", "%s, %s free", s, t);
    if (v > 0) ab_row(b, "RAM clock", "%lld MHz", v / 1000000);
    v = meminfo_kb("SwapTotal");
    if (v > 0) { human(s, sizeof(s), v * 1024.0); ab_row(b, "Compressed swap", "%s (zram)", s); }
    v = slurp_ll("/sys/block/mmcblk0/size");
    if (v > 0) { human(s, sizeof(s), v * 512.0); ab_row(b, "Storage", "%s eMMC", s); }
    struct statvfs fs;
    if (!statvfs("/data", &fs)) {
        human(s, sizeof(s), (double)fs.f_bavail * fs.f_frsize);
        human(t, sizeof(t), (double)fs.f_blocks * fs.f_frsize);
        ab_row(b, "User data", "%s free of %s", s, t);
    }
    ab_row(b, "Display", "720 \xC3\x97 720 MIPI-DSI, capacitive touch");
    ab_row(b, "Wi-Fi / Bluetooth", "Seekwave EA6621Q (SDIO)");
    slurp("/sys/class/net/wlan0/address", s, sizeof(s));
    for (char *p = s; *p; p++) *p = (char)toupper((unsigned char)*p);
    ab_row(b, "Wi-Fi MAC", "%s", s);
    if (!bt_addr(s, sizeof(s))) ab_row(b, "Bluetooth MAC", "%s", s);
    ab_row(b, "Sensors", "SCD40 CO\xE2\x82\x82, SGP40 VOC, SHT4x, OPT3004, PM laser");
    ab_row(b, "Audio", "RK817 codec, speaker, microphone");
    v = slurp_ll("/sys/class/power_supply/battery/capacity");
    long long mv = slurp_ll("/sys/class/power_supply/battery/voltage_now");
    if (v >= 0) ab_row(b, "Battery", "%lld %%, %.2f V", v, mv > 0 ? mv / 1e6 : 0);
    v = slurp_ll("/sys/class/thermal/thermal_zone0/temp");
    if (v > 0) ab_row(b, "Chip temperature", "%.0f \xC2\xB0" "C", v / 1000.0);

    ab_section(b, "Network", 0);
    if (!if_ipv4("wlan0", s, sizeof(s))) ab_row(b, "IP address", "%s", s);
    else ab_row(b, "IP address", "Not connected");

    ab_section(b, "Software", 0);
    char rel[512];
    if (slurp("/etc/qpam-release", rel, sizeof(rel)) > 0) {
        char *ver = strstr(rel, "VERSION="), *bd = strstr(rel, "BUILD=");
        if (ver) { sscanf(ver + 8, "%63s", u); ab_row(b, "Firmware", "%s", u); }
        if (bd) { sscanf(bd + 6, "%63[^\n]", u); ab_row(b, "Built", "%s", u); }
    }
    slurp("/etc/debian_version", s, sizeof(s));
    ab_row(b, "Debian", "%s", s);
    struct utsname un;
    if (!uname(&un)) ab_row(b, "Kernel", "Linux %s", un.release);
    slurp("/proc/cmdline", rel, sizeof(rel));
    char *fw = strstr(rel, "androidboot.fwver=");
    if (fw) {
        char bl31[32] = "", bl32[32] = "", ub[64] = "";
        sscanf(fw + 18, "bl31-%31[^,],bl32-%31[^,],uboot-%63s", bl31, bl32, ub);
        char *dash = strrchr(ub, '-');
        if (ub[0]) ab_row(b, "U-Boot", "built %s", dash ? dash + 1 : ub);
        if (bl31[0]) ab_row(b, "Trust", "BL31 %s, OP-TEE %s", bl31, bl32);
    }
    double up = 0;
    if (slurp("/proc/uptime", s, sizeof(s)) > 0) up = atof(s);
    int d = (int)(up / 86400), h = (int)(up / 3600) % 24, m = (int)(up / 60) % 60;
    if (d) ab_row(b, "Uptime", "%d d %d h %d min", d, h, m);
    else ab_row(b, "Uptime", "%d h %d min", h, m);
    bprintf(b, "]}]}");
}
