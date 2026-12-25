/*
 * SIP phone: baresip (qpam-phone.service) does SIP, audio, echo cancelling;
 * airsvc talks to it over its ctrl_tcp socket (127.0.0.1:4444, netstring JSON)
 * and turns its events into a small state the web UI polls in /api/now.
 *
 *   GET /api/phone/state              -> {"enabled":..,"reg":"..","call":"..",...}
 *   GET /api/phone/dial?n=600         -> dial a number or sip: URI
 *   GET /api/phone/answer | hangup
 *   GET /api/phone/mute?on=1|0
 *   GET /api/phone/dtmf?d=123#
 *
 * Settings: phone (0/1), sip_server, sip_user, sip_pass (never sent back),
 * phone_answer (manual/auto). Changing them rewrites /data/qpam/phone/accounts
 * (mode 600) and restarts qpam-phone.
 */
#define PHONE_DIR "/data/qpam/phone"
#define PHONE_PORT 4444

static int ph_fd = -1, ph_state;            /* 0 closed, 1 connecting, 2 connected */
static time_t ph_next_try, ph_call_t0, ph_ring_t0;
static char ph_in[8192];
static size_t ph_in_n;
static char ph_reg[96] = "Off";
static char ph_call[16] = "idle";           /* idle, incoming, outgoing, ringing, active */
static char ph_peer[128], ph_peer_name[96], ph_end[96];
static time_t ph_end_t;
static int ph_muted, ph_tok, ph_local_end, ph_answered, ph_missed;
static char ph_dir;                         /* 'i' incoming, 'o' outgoing */
static int ph_ok(const char *v);

/* ---- call history: one JSON object per line, newest last, kept to HIST_MAX lines ---- */
#define HIST_FILE PHONE_DIR "/history.jsonl"
#define HIST_MAX 200
static void ph_hist_add(const char *kind, long dur)
{
    char peer[160] = "", name[120] = "";
    jesc(peer, sizeof peer, ph_peer);
    jesc(name, sizeof name, ph_peer_name);
    char line[512];
    int n = snprintf(line, sizeof line, "{\"t\":%ld,\"kind\":\"%s\",\"dur\":%ld,\"peer\":\"%s\",\"name\":\"%s\"}\n",
                     (long)time(NULL), kind, dur, peer, name);
    mkdir(PHONE_DIR, 0700);
    /* trim: keep the newest HIST_MAX-1 lines, then append */
    FILE *f = fopen(HIST_FILE, "r");
    char **keep = NULL;
    int nk = 0;
    if (f) {
        char l[600];
        keep = calloc(HIST_MAX, sizeof *keep);
        while (fgets(l, sizeof l, f)) {
            if (nk == HIST_MAX - 1) { free(keep[0]); memmove(keep, keep + 1, (HIST_MAX - 2) * sizeof *keep); nk--; }
            keep[nk++] = strdup(l);
        }
        fclose(f);
    }
    f = fopen(HIST_FILE ".tmp", "w");
    if (f) {
        for (int i = 0; i < nk; i++) fputs(keep[i], f);
        fwrite(line, 1, n, f);
        fclose(f);
        rename(HIST_FILE ".tmp", HIST_FILE);
    }
    for (int i = 0; i < nk; i++) free(keep[i]);
    free(keep);
}
static void ph_hist_json(buf_t *b)
{
    bput(b, "[", 1);
    FILE *f = fopen(HIST_FILE, "r");
    int first = 1;
    if (f) {
        char l[600];
        while (fgets(l, sizeof l, f)) {
            size_t n = strcspn(l, "\n");
            if (n < 2 || l[0] != '{') continue;
            if (!first) bput(b, ",", 1);
            bput(b, l, n);
            first = 0;
        }
        fclose(f);
    }
    bput(b, "]", 1);
}

/* ---- contacts: "name<TAB>number" per line ---- */
#define CONTACTS_FILE PHONE_DIR "/contacts.tsv"
#define CONTACTS_MAX 300
typedef struct { char name[64], num[64]; } ph_contact_t;
static int ph_contacts_load(ph_contact_t *c)
{
    FILE *f = fopen(CONTACTS_FILE, "r");
    int n = 0;
    if (!f) return 0;
    char l[200];
    while (n < CONTACTS_MAX && fgets(l, sizeof l, f)) {
        l[strcspn(l, "\r\n")] = 0;
        char *t = strchr(l, '\t');
        if (!t) continue;
        *t = 0;
        snprintf(c[n].name, sizeof c[n].name, "%s", l);
        snprintf(c[n].num, sizeof c[n].num, "%s", t + 1);
        n++;
    }
    fclose(f);
    return n;
}
static void ph_contacts_save(const ph_contact_t *c, int n)
{
    mkdir(PHONE_DIR, 0700);
    FILE *f = fopen(CONTACTS_FILE ".tmp", "w");
    if (!f) return;
    for (int i = 0; i < n; i++) fprintf(f, "%s\t%s\n", c[i].name, c[i].num);
    fclose(f);
    rename(CONTACTS_FILE ".tmp", CONTACTS_FILE);
}
static void ph_contacts_json(buf_t *b)
{
    ph_contact_t *c = calloc(CONTACTS_MAX, sizeof *c);
    int n = ph_contacts_load(c);
    bput(b, "[", 1);
    for (int i = 0; i < n; i++) {
        if (i) bput(b, ",", 1);
        bprintf(b, "{\"id\":%d,\"name\":", i);
        bstr(b, c[i].name);
        bput(b, ",\"num\":", 7);
        bstr(b, c[i].num);
        bput(b, "}", 1);
    }
    bput(b, "]", 1);
    free(c);
}
/* id < 0: add; empty name and number: delete */
static int ph_contact_set(int id, const char *name, const char *num)
{
    if (strpbrk(name, "\t\r\n") || strpbrk(num, "\t\r\n") || (num[0] && !ph_ok(num))) return -1;
    ph_contact_t *c = calloc(CONTACTS_MAX, sizeof *c);
    int n = ph_contacts_load(c), rc = 0;
    if (id < 0) {
        if (n < CONTACTS_MAX && num[0]) {
            snprintf(c[n].name, sizeof c[n].name, "%s", name[0] ? name : num);
            snprintf(c[n].num, sizeof c[n].num, "%s", num);
            n++;
        } else rc = -1;
    } else if (id < n) {
        if (!name[0] && !num[0]) { memmove(c + id, c + id + 1, (n - id - 1) * sizeof *c); n--; }
        else if (num[0]) {
            snprintf(c[id].name, sizeof c[id].name, "%s", name[0] ? name : num);
            snprintf(c[id].num, sizeof c[id].num, "%s", num);
        } else rc = -1;
    } else rc = -1;
    if (!rc) ph_contacts_save(c, n);
    free(c);
    return rc;
}

static void ph_close(void)
{
    if (ph_fd >= 0) close(ph_fd);
    ph_fd = -1;
    ph_state = 0;
    ph_in_n = 0;
    ph_next_try = time(NULL) + 3;
}

/* value of "key":"..." in a flat JSON object (unescapes \" and \\ only) */
static int ph_jstr(const char *j, const char *key, char *out, size_t len)
{
    char pat[40];
    snprintf(pat, sizeof pat, "\"%s\":\"", key);
    const char *p = strstr(j, pat);
    out[0] = 0;
    if (!p) return 0;
    p += strlen(pat);
    size_t n = 0;
    while (*p && *p != '"' && n < len - 1) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = 0;
    return 1;
}

/* "sip:600@192.168.1.10;transport=udp" -> "600" */
static void ph_short_uri(const char *uri, char *out, size_t len)
{
    const char *p = strncmp(uri, "sip:", 4) ? uri : uri + 4;
    size_t n = strcspn(p, "@;>");
    if (n >= len) n = len - 1;
    memcpy(out, p, n);
    out[n] = 0;
}

static void ph_send(const char *cmd, const char *params)
{
    if (ph_fd < 0 || ph_state != 2) return;
    char e[256] = "", js[400];
    jesc(e, sizeof e, params ? params : "");
    int n = snprintf(js, sizeof js, "{\"command\":\"%s\",\"params\":\"%s\",\"token\":\"t%d\"}",
                     cmd, e, ++ph_tok);
    char ns[480];
    int m = snprintf(ns, sizeof ns, "%d:%s,", n, js);
    if (write(ph_fd, ns, m) != m) ph_close();
}

static void ph_event(const char *j)
{
    char type[40], prm[128], uri[160], name[96], data[512];
    if (strstr(j, "\"response\":true")) {      /* answer to "reginfo" (sent on attach) */
        if (ph_jstr(j, "data", data, sizeof data) && strstr(data, "User Agents")) {
            if (strstr(data, "OK ")) snprintf(ph_reg, sizeof ph_reg, "Registered");
            else if (strstr(data, "ERR") || strstr(data, "(0)")) snprintf(ph_reg, sizeof ph_reg, "Not registered");
            rev++;
        }
        return;
    }
    if (!strstr(j, "\"event\":true")) return;
    ph_jstr(j, "type", type, sizeof type);
    ph_jstr(j, "param", prm, sizeof prm);
    if (!strcmp(type, "REGISTERING")) { if (strncmp(ph_reg, "Registered", 10)) snprintf(ph_reg, sizeof ph_reg, "Connecting…"); }
    else if (!strcmp(type, "REGISTER_OK")) snprintf(ph_reg, sizeof ph_reg, "Registered");
    else if (!strcmp(type, "REGISTER_FAIL")) snprintf(ph_reg, sizeof ph_reg, "Not registered: %s", prm[0] ? prm : "no answer");
    else if (!strcmp(type, "UNREGISTERING")) snprintf(ph_reg, sizeof ph_reg, "Off");
    else if (!strncmp(type, "CALL_", 5)) {
        if (ph_jstr(j, "peeruri", uri, sizeof uri)) ph_short_uri(uri, ph_peer, sizeof ph_peer);
        if (ph_jstr(j, "peerdisplayname", name, sizeof name)) snprintf(ph_peer_name, sizeof ph_peer_name, "%s", name);
        if (!strcmp(type, "CALL_INCOMING")) {
            snprintf(ph_call, sizeof ph_call, "incoming");
            ph_local_end = 0;
            ph_dir = 'i';
            ph_answered = 0;
            ph_ring_t0 = time(NULL);
            ph_muted = 0;
            if (g_screen_off) { screen_set(1); mqtt_dirty(); }
        } else if (!strcmp(type, "CALL_OUTGOING")) {
            snprintf(ph_call, sizeof ph_call, "outgoing");
            ph_muted = 0;
            ph_dir = 'o';
            ph_answered = 0;
        } else if (!strcmp(type, "CALL_RINGING") || !strcmp(type, "CALL_PROGRESS")) {
            if (strcmp(ph_call, "incoming")) snprintf(ph_call, sizeof ph_call, "ringing");
        } else if (!strcmp(type, "CALL_ESTABLISHED")) {
            snprintf(ph_call, sizeof ph_call, "active");
            ph_call_t0 = time(NULL);
            ph_answered = 1;
        } else if (!strcmp(type, "CALL_CLOSED")) {
            long d = (long)(time(NULL) - ph_call_t0);
            if (!strcmp(ph_call, "active")) snprintf(ph_end, sizeof ph_end, "Call ended · %ld:%02ld", d / 60, d % 60);
            else if (!strcmp(ph_call, "incoming")) snprintf(ph_end, sizeof ph_end, ph_local_end ? "Declined" : "Missed call");
            else if (!ph_local_end && prm[0] && !strstr(prm, "by user")) snprintf(ph_end, sizeof ph_end, "%s", prm);
            else snprintf(ph_end, sizeof ph_end, "Call ended");
            if (ph_dir) {
                const char *k = ph_dir == 'o' ? "out" : ph_answered ? "in" : ph_local_end ? "declined" : "missed";
                ph_hist_add(k, ph_answered ? d : 0);
                if (!strcmp(k, "missed")) ph_missed++;
            }
            ph_dir = 0;
            ph_local_end = 0;
            ph_end_t = time(NULL);
            snprintf(ph_call, sizeof ph_call, "idle");
            ph_muted = 0;
        }
    }
    rev++;
}

static void ph_read(void)
{
    ssize_t r = read(ph_fd, ph_in + ph_in_n, sizeof ph_in - 1 - ph_in_n);
    if (r <= 0) { ph_close(); snprintf(ph_reg, sizeof ph_reg, "Phone service stopped"); return; }
    ph_in_n += r;
    ph_in[ph_in_n] = 0;
    for (;;) {                                    /* netstrings: <len>:<json>, */
        char *colon = memchr(ph_in, ':', ph_in_n);
        if (!colon) break;
        long len = strtol(ph_in, NULL, 10);
        size_t head = colon - ph_in + 1;
        if (len <= 0 || len > (long)sizeof ph_in - 16) { ph_close(); return; }
        if (head + len + 1 > ph_in_n) break;
        char save = ph_in[head + len];
        ph_in[head + len] = 0;
        ph_event(ph_in + head);
        ph_in[head + len] = save;
        memmove(ph_in, ph_in + head + len + 1, ph_in_n - head - len - 1);
        ph_in_n -= head + len + 1;
        ph_in[ph_in_n] = 0;
    }
    if (ph_in_n >= sizeof ph_in - 1) ph_in_n = 0;   /* garbage: drop */
}

static int phone_fds(fd_set *rf, fd_set *wf)
{
    if (ph_fd < 0) return -1;
    if (ph_state == 1) FD_SET(ph_fd, wf); else FD_SET(ph_fd, rf);
    return ph_fd;
}
static void phone_io(fd_set *rf, fd_set *wf)
{
    if (ph_fd < 0) return;
    if (ph_state == 1 && FD_ISSET(ph_fd, wf)) {
        int err = 0;
        socklen_t l = sizeof err;
        getsockopt(ph_fd, SOL_SOCKET, SO_ERROR, &err, &l);
        if (err) { ph_close(); return; }
        ph_state = 2;
        snprintf(ph_reg, sizeof ph_reg, "Connecting…");
        ph_send("reginfo", NULL);
    } else if (ph_state == 2 && FD_ISSET(ph_fd, rf)) ph_read();
}
static void phone_tick(void)
{
    if (!sint("phone")) {
        if (ph_fd >= 0) ph_close();
        snprintf(ph_reg, sizeof ph_reg, "Off");
        snprintf(ph_call, sizeof ph_call, "idle");
        return;
    }
    if (ph_fd >= 0 || time(NULL) < ph_next_try) return;
    ph_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PHONE_PORT) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (ph_fd < 0) { ph_close(); return; }
    if (connect(ph_fd, (struct sockaddr *)&a, sizeof a) && errno != EINPROGRESS) { ph_close(); return; }
    ph_state = 1;
}

/* a value baresip's account line can carry as-is */
static int ph_ok(const char *v)
{
    return !strpbrk(v, ";<>\"\\ \t\r\n");
}
// ringtone name -> file in baresip's audio path; unknown names fall back to the default
static const char *ph_ring_file(const char *n)
{
    static const char *const names[] = {"pulse", "dual", "chime", "bell", "flutey"};
    static char f[32];
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(n, names[i])) { snprintf(f, sizeof f, "ring_%s.wav", n); return f; }
    return "ring.wav";
}

static void phone_apply(void)
{
    mkdir(PHONE_DIR, 0700);
    const char *srv = sget("sip_server"), *usr = sget("sip_user"), *pw = sget("sip_pass");
    FILE *f = fopen(PHONE_DIR "/accounts.tmp", "w");
    if (f) {
        fchmod(fileno(f), 0600);
        if (srv[0] && usr[0] && ph_ok(srv) && ph_ok(usr) && ph_ok(pw))
            fprintf(f, "<sip:%s@%s>;auth_pass=%s;regint=300;answermode=%s\n", usr, srv, pw,
                    strcmp(sget("phone_answer"), "auto") ? "manual" : "auto");
        fclose(f);
        rename(PHONE_DIR "/accounts.tmp", PHONE_DIR "/accounts");
    }
    // ringtone: the service adds it to baresip's config ("trill" = baresip's ring.wav)
    const char *rt = ph_ring_file(sget("ringtone"));
    f = fopen(PHONE_DIR "/ringtone.tmp", "w");
    if (f) { fprintf(f, "%s\n", rt); fclose(f); rename(PHONE_DIR "/ringtone.tmp", PHONE_DIR "/ringtone"); }
    if (ph_fd >= 0) ph_close();
    ph_next_try = time(NULL) + 2;
    snprintf(ph_call, sizeof ph_call, "idle");
    snprintf(ph_reg, sizeof ph_reg, sint("phone") ? "Starting…" : "Off");
    const char *on[] = {"/usr/bin/systemctl", "--no-block", "restart", "qpam-phone", NULL};
    const char *off[] = {"/usr/bin/systemctl", "--no-block", "stop", "qpam-phone", NULL};
    spawn(sint("phone") && srv[0] && usr[0] ? on : off);
    if (sint("phone") && !(srv[0] && usr[0])) snprintf(ph_reg, sizeof ph_reg, "Set the server and extension");
    else if (sint("phone") && !(ph_ok(srv) && ph_ok(usr) && ph_ok(pw)))
        snprintf(ph_reg, sizeof ph_reg, "Spaces, quotes, ; < > can't be used");
}
static void phone_boot(void)
{
    if (sint("phone")) phone_apply();
}

static void phone_json(buf_t *b)
{
    time_t now = time(NULL);
    bprintf(b, "{\"enabled\":%d,\"reg\":", sint("phone"));
    bstr(b, ph_reg);
    bput(b, ",\"call\":", 8);
    bstr(b, ph_call);
    bput(b, ",\"peer\":", 8);
    bstr(b, ph_peer);
    bput(b, ",\"name\":", 8);
    bstr(b, ph_peer_name);
    bprintf(b, ",\"missed\":%d,\"muted\":%d,\"secs\":%ld,\"ring_secs\":%ld,\"ended\":", ph_missed, ph_muted,
            strcmp(ph_call, "active") ? 0L : (long)(now - ph_call_t0),
            strcmp(ph_call, "incoming") ? 0L : (long)(now - ph_ring_t0));
    bstr(b, now - ph_end_t < 4 ? (ph_end[0] ? ph_end : "Call ended") : "");
    bput(b, "}", 1);
}
static void phone_now_json(buf_t *b)
{
    bput(b, ",\"phone\":", 9);
    phone_json(b);
}

static int phone_route(const char *url, const char *q, buf_t *b)
{
    if (strncmp(url, "/api/phone/", 11)) return 0;
    const char *w = url + 11;
    char v[96];
    if (!strcmp(w, "dial")) {
        qstr(q, "n", v, sizeof v);
        if (v[0] && ph_ok(v) && !strcmp(ph_call, "idle")) {
            snprintf(ph_peer, sizeof ph_peer, "%s", v);
            ph_peer_name[0] = 0;
            snprintf(ph_call, sizeof ph_call, "outgoing");
            ph_local_end = 0;
            ph_dir = 'o';
            ph_answered = 0;
            ph_send("dial", v);
        }
    } else if (!strcmp(w, "answer")) ph_send("accept", NULL);
    else if (!strcmp(w, "hangup")) {
        ph_local_end = 1;
        ph_send("hangup", NULL);
        if (!strcmp(ph_call, "outgoing")) snprintf(ph_call, sizeof ph_call, "idle");
    } else if (!strcmp(w, "mute")) {
        qstr(q, "on", v, sizeof v);
        ph_muted = atoi(v) != 0;
        ph_send("mute", ph_muted ? "yes" : "no");
    } else if (!strcmp(w, "dtmf")) {
        qstr(q, "d", v, sizeof v);
        if (v[strspn(v, "0123456789*#")] == 0) ph_send("sndcode", v);
    } else if (!strcmp(w, "history")) { ph_hist_json(b); return 1; }
    else if (!strcmp(w, "history/clear")) { unlink(HIST_FILE); ph_missed = 0; bput(b, "[]", 2); return 1; }
    else if (!strcmp(w, "seen")) ph_missed = 0;
    else if (!strcmp(w, "contacts")) { ph_contacts_json(b); return 1; }
    else if (!strcmp(w, "contact/set")) {
        char name[64], num[64];
        qstr(q, "name", name, sizeof name);
        qstr(q, "num", num, sizeof num);
        int rc = ph_contact_set(qint(q, "id", -1), name, num);
        bprintf(b, "{\"ok\":%s}", rc ? "false" : "true");
        return 1;
    } else if (!strcmp(w, "preview")) {     // play a ringtone once (Settings > Phone > Ringtone)
        char n[16], path[96];
        qstr(q, "t", n, sizeof n);
        snprintf(path, sizeof path, "/opt/baresip/share/baresip/%s", ph_ring_file(n));
        if (!strcmp(ph_call, "idle")) {
            const char *a[] = {"/bin/sh", "-c", "pkill -x aplay; exec /usr/bin/aplay -q -D qpam_spk \"$0\"", path, NULL};
            spawn(a);
        }
        bprintf(b, "{\"ok\":1}");
        return 1;
    } else if (strcmp(w, "state")) return 0;
    rev++;
    phone_json(b);
    return 1;
}
