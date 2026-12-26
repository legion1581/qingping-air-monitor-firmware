/*
 * srp.inc.c: the accessory's side of SRP-6a as HomeKit uses it (RFC 5054 3072-bit group, g = 5,
 * SHA-512, user "Pair-Setup"). Numbers are 48 little-endian 64-bit words, Montgomery arithmetic.
 */
#define LW 48
#define LB 384
typedef unsigned __int128 u128;
typedef struct { u64 w[LW]; } num_t;

static const char N_HEX[] =
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B139B22514A08798E3404DD"
    "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
    "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
    "83655D23DCA3AD961C62F356208552BB9ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
    "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF6955817183995497CEA956AE515D2261898FA0510"
    "15728E5A8AAAC42DAD33170D04507A33A85521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7"
    "ABF5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864D87602733EC86A64521F2B18177B200C"
    "BBE117577A615D6C770988C0BAD946E208E24FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF";
static num_t bn_N, bn_R2;       /* the modulus, 2^6144 mod N */
static u64 bn_n0;               /* -1/N mod 2^64 */

static void bn_get(num_t *r, const u8 *p)       /* 384 bytes, big endian */
{
    for (int i = 0; i < LW; i++) { u64 v = 0; for (int j = 0; j < 8; j++) v = v << 8 | p[LB - 8 * (i + 1) + j]; r->w[i] = v; }
}
static void bn_put(u8 *p, const num_t *a)
{
    for (int i = 0; i < LW; i++) for (int j = 0; j < 8; j++) p[LB - 1 - 8 * i - j] = a->w[i] >> (8 * j);
}
/* r = a - N, or a unchanged when a < N and there is no carry word; same work either way */
static void bn_red(num_t *r, const u64 *a, u64 carry)
{
    u64 t[LW], br = 0;
    for (int i = 0; i < LW; i++) { u128 d = (u128)a[i] - bn_N.w[i] - br; t[i] = d; br = (u64)(d >> 64) & 1; }
    u64 keep = -(u64)(br > carry);              /* all ones: a < N */
    for (int i = 0; i < LW; i++) r->w[i] = (a[i] & keep) | (t[i] & ~keep);
    crypto_wipe(t, sizeof t);
}
static void bn_add(num_t *r, const num_t *a, const num_t *b)
{
    u64 t[LW], c = 0;
    for (int i = 0; i < LW; i++) { u128 s = (u128)a->w[i] + b->w[i] + c; t[i] = s; c = s >> 64; }
    bn_red(r, t, c);
}
static void bn_mont(num_t *r, const num_t *a, const num_t *b)     /* a * b / 2^3072 mod N */
{
    u64 t[LW + 2] = {0};
    for (int i = 0; i < LW; i++) {
        u64 c = 0;
        for (int j = 0; j < LW; j++) { u128 s = (u128)a->w[j] * b->w[i] + t[j] + c; t[j] = s; c = s >> 64; }
        u128 s = (u128)t[LW] + c; t[LW] = s; t[LW + 1] = s >> 64;
        u64 m = t[0] * bn_n0;
        s = (u128)m * bn_N.w[0] + t[0]; c = s >> 64;
        for (int j = 1; j < LW; j++) { s = (u128)m * bn_N.w[j] + t[j] + c; t[j - 1] = s; c = s >> 64; }
        s = (u128)t[LW] + c; t[LW - 1] = s; t[LW] = t[LW + 1] + (u64)(s >> 64);
    }
    bn_red(r, t, t[LW]);
    crypto_wipe(t, sizeof t);
}
static void bn_mul(num_t *r, const num_t *a, const num_t *b) { num_t t; bn_mont(&t, a, &bn_R2); bn_mont(r, &t, b); }
static void bn_exp(num_t *r, const num_t *g, const u8 *e, int n)   /* e: n bytes, big endian */
{
    num_t one = {{1}}, a, x, t;
    bn_mont(&a, &one, &bn_R2); bn_mont(&x, g, &bn_R2);
    for (int i = 0; i < n * 8; i++) {
        bn_mont(&a, &a, &a); bn_mont(&t, &a, &x);
        u64 m = -(u64)(e[i / 8] >> (7 - i % 8) & 1);
        for (int j = 0; j < LW; j++) a.w[j] = (t.w[j] & m) | (a.w[j] & ~m);
    }
    bn_mont(r, &a, &one);
    crypto_wipe(&a, sizeof a); crypto_wipe(&x, sizeof x); crypto_wipe(&t, sizeof t);
}
static int bn_zero(const num_t *a) { u64 o = 0; for (int i = 0; i < LW; i++) o |= a->w[i]; return !o; }
static void bn_init(void)
{
    u8 b[LB];
    for (int i = 0; i < LB; i++) { unsigned v; sscanf(N_HEX + 2 * i, "%2x", &v); b[i] = v; }
    bn_get(&bn_N, b);
    u64 inv = 1;
    for (int i = 0; i < 6; i++) inv *= 2 - bn_N.w[0] * inv;
    bn_n0 = -inv;
    num_t r = {{1}};
    for (int i = 0; i < 2 * LB * 8; i++) bn_add(&r, &r, &r);
    bn_R2 = r;
}

typedef struct {
    u8 salt[16], v[LB], b[32], B[LB];   /* made for M2 */
    u8 K[64], M2[64];                   /* after a good proof */
} srp_t;

static void sha_parts(u8 out[64], int n, ...)      /* n pairs of pointer, size_t */
{
    crypto_sha512_ctx c; va_list a;
    crypto_sha512_init(&c); va_start(a, n);
    while (n--) { const u8 *p = va_arg(a, const u8 *); size_t l = va_arg(a, size_t); crypto_sha512_update(&c, p, l); }
    va_end(a); crypto_sha512_final(&c, out);
}
static void srp_start(srp_t *s, const char *code)     /* code: "123-45-678" */
{
    static const u8 five = 5;
    u8 h[64], g[LB] = {0}, N[LB]; num_t G = {{5}}, v, t, k = {{0}}; 
    rnd(s->salt, 16);
    sha_parts(h, 3, "Pair-Setup", (size_t)10, ":", (size_t)1, code, strlen(code));
    sha_parts(h, 2, s->salt, (size_t)16, h, (size_t)64);
    bn_exp(&v, &G, h, 64); bn_put(s->v, &v);
    g[LB - 1] = five; bn_put(N, &bn_N);
    sha_parts(h, 2, N, (size_t)LB, g, (size_t)LB);     /* k */
    u8 kb[LB] = {0}; memcpy(kb + LB - 64, h, 64); bn_get(&k, kb);
    do {                                              /* no leading zero byte in B: some peers drop it */
        rnd(s->b, 32);
        num_t gb, kv; bn_exp(&gb, &G, s->b, 32); bn_mul(&kv, &k, &v); bn_add(&t, &gb, &kv);
        bn_put(s->B, &t);
    } while (!s->B[0]);
    crypto_wipe(h, sizeof h); crypto_wipe(&v, sizeof v);
}
/* 1 when the proof M1 is right: K and M2 are set then */
static int srp_check(srp_t *s, const u8 *A, size_t An, const u8 M1[64])
{
    static const u8 five = 5;
    u8 Ap[LB] = {0}, u[64], N[LB], hN[64], hg[64], hx[64], hI[64], S[LB]; num_t a, v, t; int ok = 0;
    if (!An || An > LB) return 0;
    memcpy(Ap + LB - An, A, An); bn_get(&a, Ap);
    bn_red(&t, a.w, 0);
    if (bn_zero(&t)) return 0;
    a = t;
    sha_parts(u, 2, Ap, (size_t)LB, s->B, (size_t)LB);
    bn_get(&v, s->v); bn_exp(&t, &v, u, 64); bn_mul(&t, &a, &t); bn_exp(&t, &t, s->b, 32); bn_put(S, &t);
    bn_put(N, &bn_N); sha_parts(hN, 1, N, (size_t)LB); sha_parts(hg, 1, &five, (size_t)1);
    for (int i = 0; i < 64; i++) hx[i] = hN[i] ^ hg[i];
    sha_parts(hI, 1, "Pair-Setup", (size_t)10);
    /* implementations differ in hashing A and S with or without leading zero bytes: accept both */
    size_t za = 0, zs = 0;
    while (za < LB - 1 && !Ap[za]) za++;
    while (zs < LB - 1 && !S[zs]) zs++;
    for (int i = 0; i < 4 && !ok; i++) {
        size_t oa = i & 1 ? za : 0, os = i & 2 ? zs : 0; u8 K[64], m[64];
        sha_parts(K, 1, S + os, LB - os);
        sha_parts(m, 6, hx, (size_t)64, hI, (size_t)64, s->salt, (size_t)16, Ap + oa, LB - oa, s->B, (size_t)LB, K, (size_t)64);
        if (!crypto_verify64(m, M1)) {
            memcpy(s->K, K, 64); sha_parts(s->M2, 3, Ap + oa, LB - oa, m, (size_t)64, K, (size_t)64); ok = 1;
        }
        crypto_wipe(K, sizeof K);
    }
    crypto_wipe(S, sizeof S); crypto_wipe(&t, sizeof t);
    return ok;
}
