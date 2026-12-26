/*
 * MQTT link to Home Assistant: one persistent connection (MQTT 3.1.1, QoS 0), driven by
 * airsvc's select() loop, never blocking it for long (non-blocking connect, 3 s send timeout).
 *
 * On connect: availability "online" (LWT "offline"), HA discovery for every entity (retained),
 * subscribe qpam/<name>/set/#, then the state. State again every 60 s and right after a
 * command or a change the UI makes. Topics (node = the device name setting):
 *   qpam/<node>/state   JSON: readings, battery, lux, screen, volume
 *   qpam/<node>/avail   online / offline
 *   qpam/<node>/set/<x> screen ON|OFF, volume 0-100, chime PRESS, message <text>,
 *                       update install, update_check PRESS
 *   qpam/<node>/update  firmware update entity state (ota.inc.c: versions, notes, progress)
 * Included by airsvc.c after the screen helpers.
 */
/* the firmware update entity lives with the updater (ota.inc.c, included after this file) */
static int mq_update_discovery(const char *dev);
static int mq_update_pub(int force);
static void ota_from_mqtt(const char *what);
static int mq_fd = -1, mq_state;               /* 0 idle, 1 connecting, 2 waiting CONNACK, 3 up */
static time_t mq_next_try, mq_last_rx, mq_last_ping, mq_last_state;
static int mq_dirty;                           /* publish the state soon */
static unsigned char mq_rx[8192];
static int mq_rxn;
static char mqtt_status_s[160] = "Off";

static int mq_str(unsigned char *p, const char *s)
{
    int n = (int)strlen(s);
    p[0] = n >> 8; p[1] = n & 0xff;
    memcpy(p + 2, s, n);
    return n + 2;
}
static int mq_len(unsigned char *p, int n)
{
    int i = 0;
    do { unsigned char d = n % 128; n /= 128; if (n) d |= 0x80; p[i++] = d; } while (n);
    return i;
}
static int mq_send(int type, const unsigned char *body, int n)
{
    unsigned char h[5];
    int k = 1;
    if (mq_fd < 0) return -1;
    h[0] = (unsigned char)type;
    k += mq_len(h + 1, n);
    if (send(mq_fd, h, k, MSG_NOSIGNAL) != k) return -1;
    return n == 0 || send(mq_fd, body, n, MSG_NOSIGNAL) == n ? 0 : -1;
}
static int mq_pub(const char *topic, const char *payload, int retain)
{
    static unsigned char b[4096];
    int n = mq_str(b, topic), pl = (int)strlen(payload);
    if (n + pl > (int)sizeof b) return -1;
    memcpy(b + n, payload, pl);
    return mq_send(0x30 | (retain ? 1 : 0), b, n + pl);
}

static void mq_close(const char *why)
{
    if (mq_fd >= 0) close(mq_fd);
    mq_fd = -1;
    mq_state = 0;
    mq_next_try = time(NULL) + 15;
    if (why) snprintf(mqtt_status_s, sizeof mqtt_status_s, "%s", why);
}

static void mq_topic(char *t, size_t n, const char *leaf) { snprintf(t, n, "qpam/%s/%s", sget("name"), leaf); }

static const char *fw_version(void)
{
    static char ver[32];
    if (!ver[0]) {
        FILE *rf = fopen("/etc/qpam-release", "r");
        char l[64];
        while (rf && fgets(l, sizeof l, rf)) if (!strncmp(l, "VERSION=", 8)) sscanf(l + 8, "%31s", ver);
        if (rf) fclose(rf);
        if (!ver[0]) snprintf(ver, sizeof ver, "dev");
    }
    return ver;
}

/* discovery: one config per entity, all on one device */
static int mq_discovery(void)
{
    const char *node = sget("name"), *room = sget("mqtt_room");
    char dev[512], st[120], av[120], t[200], p[1400];
    mq_topic(st, sizeof st, "state");
    mq_topic(av, sizeof av, "avail");
    int n = snprintf(dev, sizeof dev, "\"avty_t\":\"%s\",\"dev\":{\"ids\":[\"qpam_%s\"],\"name\":\"Air Monitor %s\","
                     "\"mf\":\"Qingping (RoboLegion firmware)\",\"mdl\":\"Air Monitor 2 (CGS2)\",\"sw\":\"%s\"",
                     av, node, node, fw_version());
    if (room[0] && !strpbrk(room, "\"\\")) n += snprintf(dev + n, sizeof dev - n, ",\"sa\":\"%s\"", room);
    snprintf(dev + n, sizeof dev - n, "}");

    static const struct { const char *key, *name, *unit, *cls, *ent; } SEN[] = {
        {"temp", "Temperature", "°C", "temperature", NULL},
        {"humi", "Humidity", "%", "humidity", NULL},
        {"co2", "CO2", "ppm", "carbon_dioxide", NULL},
        {"pm25", "PM2.5", "µg/m³", "pm25", NULL},
        {"pm10", "PM10", "µg/m³", "pm10", NULL},
        {"tvoc", "eTVOC", "", NULL, NULL},
        {"noise", "Noise", "dB", "sound_pressure", NULL},
        {"battery", "Battery", "%", "battery", "diagnostic"},
        {"lux", "Illuminance", "lx", "illuminance", NULL},
    };
    for (unsigned i = 0; i < sizeof SEN / sizeof SEN[0]; i++) {
        snprintf(t, sizeof t, "homeassistant/sensor/%s/%s/config", node, SEN[i].key);
        int k = snprintf(p, sizeof p, "{\"name\":\"%s\",\"uniq_id\":\"%s_%s\",\"stat_t\":\"%s\","
                         "\"val_tpl\":\"{{ value_json.%s }}\",\"stat_cla\":\"measurement\"",
                         SEN[i].name, node, SEN[i].key, st, SEN[i].key);
        if (SEN[i].unit[0]) k += snprintf(p + k, sizeof p - k, ",\"unit_of_meas\":\"%s\"", SEN[i].unit);
        if (SEN[i].cls) k += snprintf(p + k, sizeof p - k, ",\"dev_cla\":\"%s\"", SEN[i].cls);
        if (SEN[i].ent) k += snprintf(p + k, sizeof p - k, ",\"ent_cat\":\"%s\"", SEN[i].ent);
        snprintf(p + k, sizeof p - k, ",%s}", dev);
        if (mq_pub(t, p, 1)) return -1;
    }
    char c1[140];
    /* entities of earlier versions: an empty retained config removes them from HA
     * (the screen was a light with brightness; auto brightness and the saver were switches) */
    static const char *OLD[] = {"switch/%s/alerts_sound", "light/%s/screen", "switch/%s/auto_bright",
                                "switch/%s/saver"};
    for (unsigned i = 0; i < sizeof OLD / sizeof OLD[0]; i++) {
        char o[100];
        snprintf(o, sizeof o, OLD[i], node);
        snprintf(t, sizeof t, "homeassistant/%s/config", o);
        if (mq_pub(t, "", 1)) return -1;
    }
    /* screen: on/off only (brightness stays on the monitor) */
    mq_topic(c1, sizeof c1, "set/screen");
    snprintf(t, sizeof t, "homeassistant/switch/%s/screen/config", node);
    snprintf(p, sizeof p, "{\"name\":\"Screen\",\"uniq_id\":\"%s_screen_sw\",\"icon\":\"mdi:tablet\",\"cmd_t\":\"%s\","
             "\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.screen }}\",%s}", node, c1, st, dev);
    if (mq_pub(t, p, 1)) return -1;
    mq_topic(c1, sizeof c1, "set/volume");
    snprintf(t, sizeof t, "homeassistant/number/%s/volume/config", node);
    snprintf(p, sizeof p, "{\"name\":\"Volume\",\"uniq_id\":\"%s_volume\",\"icon\":\"mdi:volume-high\",\"cmd_t\":\"%s\","
             "\"stat_t\":\"%s\",\"val_tpl\":\"{{ value_json.volume }}\",\"min\":0,\"max\":100,\"step\":5,"
             "\"unit_of_meas\":\"%%\",\"ent_cat\":\"config\",%s}", node, c1, st, dev);
    if (mq_pub(t, p, 1)) return -1;
    mq_topic(c1, sizeof c1, "set/chime");
    snprintf(t, sizeof t, "homeassistant/button/%s/chime/config", node);
    snprintf(p, sizeof p, "{\"name\":\"Chime\",\"uniq_id\":\"%s_chime\",\"icon\":\"mdi:bell\",\"cmd_t\":\"%s\","
             "\"pl_prs\":\"PRESS\",%s}", node, c1, dev);
    if (mq_pub(t, p, 1)) return -1;
    mq_topic(c1, sizeof c1, "set/message");
    snprintf(t, sizeof t, "homeassistant/notify/%s/message/config", node);
    snprintf(p, sizeof p, "{\"name\":\"Message\",\"uniq_id\":\"%s_message\",\"cmd_t\":\"%s\",%s}", node, c1, dev);
    if (mq_pub(t, p, 1)) return -1;
    return mq_update_discovery(dev);
}

static int mq_state_pub(void)
{
    static const struct { int s; const char *key; } E[] = {
        {AIR_TEMP, "temp"}, {AIR_HUMI, "humi"}, {AIR_CO2, "co2"}, {AIR_PM25, "pm25"},
        {AIR_PM10, "pm10"}, {AIR_TVOC, "tvoc"}, {AIR_NOISE, "noise"},
    };
    char p[900], st[120];
    int n = snprintf(p, sizeof p, "{");
    for (unsigned i = 0; i < sizeof E / sizeof E[0]; i++) {
        const air_reading_t *r = &snap.r[E[i].s];
        if (!r->valid) continue;
        n += snprintf(p + n, sizeof p - n, "\"%s\":%.*f,", E[i].key, air_info((air_sensor_t)E[i].s)->decimals, r->value);
    }
    if (snap.battery >= 0) n += snprintf(p + n, sizeof p - n, "\"battery\":%d,", snap.battery);
    if (snap.lux >= 0) n += snprintf(p + n, sizeof p - n, "\"lux\":%.1f,", snap.lux);
    snprintf(p + n, sizeof p - n, "\"screen\":\"%s\",\"volume\":%d}", g_screen_off ? "OFF" : "ON", sint("volume"));
    mq_topic(st, sizeof st, "state");
    mq_last_state = time(NULL);
    mq_dirty = 0;
    return mq_pub(st, p, 0);
}

static void set_setting(const char *k, const char *v)   /* store + apply, as the UI would */
{
    setting_t *s = sfind(k);
    if (!s || !strcmp(s->val, v)) return;
    snprintf(s->val, sizeof s->val, "%s", v);
    settings_save();
    settings_apply(k);
}

static void screen_set(int on)
{
    if (!on && !g_screen_off) { g_screen_off = 1; write_bl0(); }
    else if (on && g_screen_off) {
        g_screen_off = 0;
        g_locked = 0;
        air_set_brightness(settings_saved_brightness());
        auto_brightness();
    }
    rev++;
}

/* a message over the interface: wakes the screen, with the chime unless it is a quiet night */
static void show_message(const char *v)
{
    snprintf(g_msg, sizeof g_msg, "%.*s", (int)sizeof g_msg - 1, v);
    for (char *c = g_msg; *c; c++) if ((unsigned char)*c < 0x20) *c = ' ';
    g_msg_id++;
    screen_set(1);
    int dark = snap.lux >= 0 && snap.lux < 3;
    if (!(sint("quiet_night") && dark)) play_chime();
    rev++;
}
static void mq_command(const char *leaf, const char *v)
{
    int on = !strcasecmp(v, "ON") || !strcmp(v, "1");
    if (!strcmp(leaf, "screen")) screen_set(on);
    else if (!strcmp(leaf, "volume")) {
        char t[8]; int x = atoi(v);
        snprintf(t, sizeof t, "%d", x < 0 ? 0 : x > 100 ? 100 : x);
        set_setting("volume", t);
    } else if (!strcmp(leaf, "chime")) play_chime();
    else if (!strcmp(leaf, "update")) { ota_from_mqtt(v); return; }
    else if (!strcmp(leaf, "update_check")) { ota_from_mqtt("check"); return; }
    else if (!strcmp(leaf, "message")) {
        show_message(v);
    } else return;
    mq_dirty = 1;
}

static void mq_rx_packet(int type, const unsigned char *p, int n)
{
    mq_last_rx = time(NULL);
    if (mq_state == 2 && (type >> 4) == 2) {                  /* CONNACK */
        if (n < 2 || p[1]) {
            mq_close(n >= 2 && (p[1] == 4 || p[1] == 5) ? "Wrong user name or password" : "Broker refused");
            return;
        }
        mq_state = 3;
        char av[120], sub[140];
        mq_topic(av, sizeof av, "avail");
        mq_topic(sub, sizeof sub, "set/#");
        unsigned char b[200];
        int k = 0;
        b[k++] = 0; b[k++] = 1;                               /* packet id */
        k += mq_str(b + k, sub);
        b[k++] = 0;                                           /* QoS 0 */
        if (mq_pub(av, "online", 1) || mq_discovery() || mq_send(0x82, b, k) || mq_state_pub() || mq_update_pub(1))
            mq_close("Publish failed");
        else snprintf(mqtt_status_s, sizeof mqtt_status_s, "Connected");
        return;
    }
    if ((type >> 4) == 3 && n >= 2) {                         /* PUBLISH */
        int tl = p[0] << 8 | p[1], qos = (type >> 1) & 3;
        if (2 + tl > n) return;
        char topic[200], val[300];
        snprintf(topic, sizeof topic, "%.*s", tl, p + 2);
        int off = 2 + tl + (qos ? 2 : 0);
        if (off > n) return;
        snprintf(val, sizeof val, "%.*s", n - off, p + off);
        char pre[140];
        mq_topic(pre, sizeof pre, "set/");
        if (!strncmp(topic, pre, strlen(pre))) mq_command(topic + strlen(pre), val);
    }
}

static void mq_read(void)
{
    ssize_t r = recv(mq_fd, mq_rx + mq_rxn, sizeof mq_rx - mq_rxn, MSG_DONTWAIT);
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) { mq_close("Disconnected"); return; }
    if (r < 0) return;
    mq_rxn += r;
    for (;;) {
        if (mq_rxn < 2) break;
        int len = 0, mul = 1, i = 1;
        for (;;) {
            if (i >= mq_rxn) return;                          /* length not complete yet */
            len += (mq_rx[i] & 127) * mul;
            mul *= 128;
            if (!(mq_rx[i++] & 128)) break;
            if (i > 4) { mq_close("Bad packet"); return; }
        }
        if (i + len > (int)sizeof mq_rx) { mq_close("Packet too big"); return; }
        if (i + len > mq_rxn) break;
        mq_rx_packet(mq_rx[0], mq_rx + i, len);
        if (mq_fd < 0) return;
        memmove(mq_rx, mq_rx + i + len, mq_rxn - i - len);
        mq_rxn -= i + len;
    }
}

static void mq_connect_start(void)
{
    char host[128], port[8];
    snprintf(host, sizeof host, "%s", sget("mqtt_host"));
    snprintf(port, sizeof port, "%s", sget("mqtt_port")[0] ? sget("mqtt_port") : "1883");
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *ai = NULL;
    mq_next_try = time(NULL) + 15;
    if (getaddrinfo(host, port, &hints, &ai) || !ai) { snprintf(mqtt_status_s, sizeof mqtt_status_s, "Broker not found"); return; }
    mq_fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (mq_fd < 0) { freeaddrinfo(ai); return; }
    int rc = connect(mq_fd, ai->ai_addr, ai->ai_addrlen);
    freeaddrinfo(ai);
    if (rc && errno != EINPROGRESS) { mq_close("Cannot reach the broker"); return; }
    mq_state = 1;
    mq_last_rx = time(NULL);
    mq_rxn = 0;
    snprintf(mqtt_status_s, sizeof mqtt_status_s, "Connecting\xE2\x80\xA6");
}

static void mq_connected(void)                 /* TCP up: send CONNECT */
{
    int err = 0;
    socklen_t el = sizeof err;
    getsockopt(mq_fd, SOL_SOCKET, SO_ERROR, &err, &el);
    if (err) { mq_close("Cannot reach the broker"); return; }
    int fl = fcntl(mq_fd, F_GETFL);
    fcntl(mq_fd, F_SETFL, fl & ~O_NONBLOCK);   /* blocking sends with a timeout; reads stay MSG_DONTWAIT */
    struct timeval tv = { 3, 0 };
    setsockopt(mq_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    unsigned char b[600];
    int n = 0;
    const char *u = sget("mqtt_user"), *pw = sget("mqtt_pass");
    char cid[96], av[120];
    snprintf(cid, sizeof cid, "qpam-%s", sget("name"));
    mq_topic(av, sizeof av, "avail");
    n += mq_str(b + n, "MQTT");
    b[n++] = 4;                                               /* 3.1.1 */
    b[n++] = 0x02 | 0x04 | 0x20 | (u[0] ? 0x80 : 0) | (pw[0] ? 0x40 : 0);   /* clean, will (retained) */
    b[n++] = 0; b[n++] = 60;                                  /* keepalive 60 s */
    n += mq_str(b + n, cid);
    n += mq_str(b + n, av);
    n += mq_str(b + n, "offline");
    if (u[0]) n += mq_str(b + n, u);
    if (pw[0]) n += mq_str(b + n, pw);
    if (mq_send(0x10, b, n)) { mq_close("No answer from the broker"); return; }
    mq_state = 2;
}

/* called from the main loop: fds to watch */
static int mqtt_fds(fd_set *rf, fd_set *wf)
{
    if (mq_fd < 0) return -1;
    if (mq_state == 1) FD_SET(mq_fd, wf); else FD_SET(mq_fd, rf);
    return mq_fd;
}
static void mqtt_io(fd_set *rf, fd_set *wf)
{
    if (mq_fd < 0) return;
    if (mq_state == 1 && FD_ISSET(mq_fd, wf)) mq_connected();
    else if (mq_state >= 2 && FD_ISSET(mq_fd, rf)) mq_read();
}
/* every loop pass: (re)connect, keepalive, periodic state */
static void mqtt_tick(void)
{
    time_t now = time(NULL);
    if (!sint("mqtt")) { if (mq_fd >= 0) mq_close(NULL); snprintf(mqtt_status_s, sizeof mqtt_status_s, "Off"); return; }
    if (mq_fd < 0) { if (now >= mq_next_try) mq_connect_start(); return; }
    if (mq_state < 3) { if (now - mq_last_rx > 10) mq_close("No answer from the broker"); return; }
    if (now - mq_last_rx > 100) { mq_close("Connection lost"); return; }
    if (now - mq_last_ping >= 30) { mq_last_ping = now; if (mq_send(0xc0, NULL, 0)) { mq_close("Connection lost"); return; } }
    if ((mq_dirty && now - mq_last_state >= 1) || now - mq_last_state >= 60)
        if (mq_state_pub()) { mq_close("Publish failed"); return; }
    if (mq_update_pub(0)) mq_close("Publish failed");
}
/* settings changed (broker, name, room): reconnect now; the old device topics stay retained */
/* "Send now": a connected client republishes discovery and state, else (re)connects */
static void mqtt_publish_now(void)
{
    if (mq_fd >= 0 && mq_state == 3) { if (mq_discovery() || mq_state_pub() || mq_update_pub(1)) mq_close("send failed"); return; }
    mqtt_kick();
}

static void mqtt_kick(void)
{
    if (mq_fd >= 0) {
        char av[120];
        mq_topic(av, sizeof av, "avail");
        if (mq_state == 3) { mq_pub(av, "offline", 1); mq_send(0xe0, NULL, 0); }
        close(mq_fd);
        mq_fd = -1;
    }
    mq_state = 0;
    mq_next_try = 0;
}
static void mqtt_dirty(void) { mq_dirty = 1; }
static void mqtt_status_read(void) { snprintf(mqtt_status, sizeof mqtt_status, "%s", sint("mqtt") ? mqtt_status_s : "Off"); }
