/* BCM43XX.VMD: WPA2-PSK, the station's side of the 802.11i handshake.

   The card's firmware associates and encrypts; the keys are the host's
   business (on Linux, wpa_supplicant's). Only what WPA2-PSK needs: SHA-1,
   HMAC, PBKDF2, the PRF, AES-128 (key unwrap) and the four- and two-way
   handshakes with key descriptor version 2 (HMAC-SHA1, AES key wrap).
   tests/bcm43xx checks each against published vectors. */
#include "bcm.h"

/* ---- SHA-1 ---- */
struct sha { u32 h[5]; u8 b[64]; unsigned n; uint32_t total; };
#define ROL(x, n) ((x) << (n) | (x) >> (32 - (n)))
static void sha_block(u32 h[5], const u8 *p)
{
    u32 w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 16; i++) w[i] = be32(p + 4 * i);
    for (int i = 16; i < 80; i++) w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        u32 f, k, t;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        t = ROL(a, 5) + f + e + k + w[i];
        e = d; d = c; c = ROL(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}
static void sha_start(struct sha *s)
{
    s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE; s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0;
    s->n = 0; s->total = 0;
}
static void sha_add(struct sha *s, const void *data, unsigned len)
{
    const u8 *p = data;
    s->total += len;
    while (len) {
        unsigned k = 64 - s->n < len ? 64 - s->n : len;
        memcpy(s->b + s->n, p, k);
        s->n += k; p += k; len -= k;
        if (s->n == 64) { sha_block(s->h, s->b); s->n = 0; }
    }
}
static void sha_end(struct sha *s, u8 out[20])
{
    u32 bits = s->total * 8;
    u8 z = 0x80;
    sha_add(s, &z, 1);
    z = 0;
    while (s->n != 56) sha_add(s, &z, 1);
    put_be32(s->b + 56, 0);                     /* (lengths here fit 32 bits) */
    put_be32(s->b + 60, bits);
    sha_block(s->h, s->b);
    for (int i = 0; i < 5; i++) put_be32(out + 4 * i, s->h[i]);
}
void sha1(const void *data, unsigned len, u8 out[20])
{
    struct sha s;
    sha_start(&s); sha_add(&s, data, len); sha_end(&s, out);
}

/* ---- HMAC, with the key's two states kept (PBKDF2 uses them 8192 times) ---- */
struct hmac { struct sha in, out; };
static void hmac_key(struct hmac *m, const u8 *key, unsigned klen)
{
    u8 k[64], t[64];
    memset(k, 0, 64);
    if (klen > 64) sha1(key, klen, k); else memcpy(k, key, klen);
    for (int i = 0; i < 64; i++) t[i] = k[i] ^ 0x36;
    sha_start(&m->in); sha_add(&m->in, t, 64);
    for (int i = 0; i < 64; i++) t[i] = k[i] ^ 0x5C;
    sha_start(&m->out); sha_add(&m->out, t, 64);
}
static void hmac_do(const struct hmac *m, const void *d1, unsigned l1, const void *d2, unsigned l2, u8 out[20])
{
    struct sha s = m->in;
    u8 t[20];
    if (l1) sha_add(&s, d1, l1);
    if (l2) sha_add(&s, d2, l2);
    sha_end(&s, t);
    s = m->out;
    sha_add(&s, t, 20);
    sha_end(&s, out);
}
void hmac_sha1(const u8 *key, unsigned klen, const void *data, unsigned len, u8 out[20])
{
    struct hmac m;
    hmac_key(&m, key, klen);
    hmac_do(&m, data, len, 0, 0, out);
}

/* the passphrase to the pairwise master key: PBKDF2, 4096 rounds, 32 bytes */
void wpa_pmk(const char *pass, const char *ssid, unsigned ssid_len, u8 pmk[32])
{
    struct hmac m;
    hmac_key(&m, (const u8 *)pass, strlen(pass));
    for (int blk = 1; blk <= 2; blk++) {
        u8 u[20], t[20], n[4];
        put_be32(n, blk);
        hmac_do(&m, ssid, ssid_len, n, 4, u);
        memcpy(t, u, 20);
        for (int i = 1; i < 4096; i++) {
            hmac_do(&m, u, 20, 0, 0, u);
            for (int j = 0; j < 20; j++) t[j] ^= u[j];
        }
        memcpy(pmk + 20 * (blk - 1), t, blk == 1 ? 20 : 12);
    }
}

/* 802.11i's PRF-n: label, NUL, data (at most 100 bytes), a counter */
void prf_sha1(const u8 *key, unsigned klen, const char *label, const void *data, unsigned dlen, u8 *out, unsigned olen)
{
    struct hmac m;
    u8 in[160], h[20];
    unsigned l = strlen(label) + 1;
    if (l + dlen + 1 > sizeof in) return;
    memcpy(in, label, l);
    memcpy(in + l, data, dlen);
    hmac_key(&m, key, klen);
    for (u8 i = 0; olen; i++) {
        unsigned k = olen < 20 ? olen : 20;
        in[l + dlen] = i;
        hmac_do(&m, in, l + dlen + 1, 0, 0, h);
        memcpy(out, h, k);
        out += k; olen -= k;
    }
}

/* ---- AES-128 (small, not fast: a few blocks per handshake). The S-box is
   computed the first time. ---- */
static u8 sbox[256], inv[256], tabs;
static u8 xt(u8 x) { return (u8)(x << 1 ^ (x >> 7) * 0x1B); }
static void aes_tables(void)
{
    u8 p = 1, q = 1;
    if (tabs) return;
    do {
        p = p ^ xt(p);                          /* times 3 */
        q ^= q << 1; q ^= q << 2; q ^= q << 4;  /* divided by 3 */
        if (q & 0x80) q ^= 0x09;
        sbox[p] = (u8)(q ^ (q << 1 | q >> 7) ^ (q << 2 | q >> 6) ^ (q << 3 | q >> 5) ^ (q << 4 | q >> 4) ^ 0x63);
    } while (p != 1);
    sbox[0] = 0x63;
    for (int i = 0; i < 256; i++) inv[sbox[i]] = (u8)i;
    tabs = 1;
}
static void aes_expand(const u8 key[16], u8 rk[176])
{
    u8 rc = 1;
    aes_tables();
    memcpy(rk, key, 16);
    for (int i = 16; i < 176; i += 4) {
        u8 t[4];
        memcpy(t, rk + i - 4, 4);
        if (!(i & 15)) {
            u8 x = t[0];
            t[0] = sbox[t[1]] ^ rc; t[1] = sbox[t[2]]; t[2] = sbox[t[3]]; t[3] = sbox[x];
            rc = xt(rc);
        }
        for (int j = 0; j < 4; j++) rk[i + j] = rk[i - 16 + j] ^ t[j];
    }
}
static void aes_xor(u8 *s, const u8 *k) { for (int i = 0; i < 16; i++) s[i] ^= k[i]; }
void aes_encrypt(const u8 key[16], const u8 in[16], u8 out[16])
{
    u8 rk[176], s[16], t[16];
    aes_expand(key, rk);
    memcpy(s, in, 16);
    aes_xor(s, rk);
    for (int r = 1; r <= 10; r++) {
        for (int i = 0; i < 16; i++) t[i] = sbox[s[(i + 4 * (i & 3)) & 15]];
        if (r < 10)
            for (int c = 0; c < 16; c += 4) {
                u8 a = t[c] ^ t[c + 1] ^ t[c + 2] ^ t[c + 3], f = t[c];
                for (int j = 0; j < 4; j++) s[c + j] = t[c + j] ^ a ^ xt(t[c + j] ^ (j < 3 ? t[c + j + 1] : f));
            }
        else memcpy(s, t, 16);
        aes_xor(s, rk + 16 * r);
    }
    memcpy(out, s, 16);
}
void aes_decrypt(const u8 key[16], const u8 in[16], u8 out[16])
{
    u8 rk[176], s[16], t[16];
    aes_expand(key, rk);
    memcpy(s, in, 16);
    aes_xor(s, rk + 160);
    for (int r = 9; r >= 0; r--) {
        for (int i = 0; i < 16; i++) t[(i + 4 * (i & 3)) & 15] = inv[s[i]];
        aes_xor(t, rk + 16 * r);
        if (r)
            for (int c = 0; c < 16; c += 4) {
                u8 u = xt(xt(t[c] ^ t[c + 2])), v = xt(xt(t[c + 1] ^ t[c + 3])), a, f;
                t[c] ^= u; t[c + 2] ^= u; t[c + 1] ^= v; t[c + 3] ^= v;
                a = t[c] ^ t[c + 1] ^ t[c + 2] ^ t[c + 3]; f = t[c];
                for (int j = 0; j < 4; j++) s[c + j] = t[c + j] ^ a ^ xt(t[c + j] ^ (j < 3 ? t[c + j + 1] : f));
            }
        else memcpy(s, t, 16);
    }
    memcpy(out, s, 16);
}

/* RFC 3394 */
int aes_unwrap(const u8 kek[16], const u8 *in, unsigned len, u8 *out)
{
    u8 a[8], x[16];
    int n = (int)(len / 8) - 1;
    if (len < 24 || len & 7) return -1;
    memcpy(a, in, 8);
    memmove(out, in + 8, len - 8);
    for (int j = 5; j >= 0; j--)
        for (int i = n; i >= 1; i--) {
            u32 t = (u32)(n * j + i);
            memcpy(x, a, 8);
            for (int k = 0; k < 4; k++) x[7 - k] ^= (u8)(t >> (8 * k));
            memcpy(x + 8, out + 8 * (i - 1), 8);
            aes_decrypt(kek, x, x);
            memcpy(a, x, 8);
            memcpy(out + 8 * (i - 1), x + 8, 8);
        }
    for (int i = 0; i < 8; i++) if (a[i] != 0xA6) return -1;
    return 0;
}

/* ---- random numbers for our nonce: SHA-1 over a pool that every event's
   and frame's time (the CPU's cycle counter) goes into ---- */
static u8 pool[20];
static u32 pool_n;
static inline uint64_t tsc(void) { u32 a, d; __asm__ __volatile__("rdtsc" : "=a"(a), "=d"(d)); return (uint64_t)d << 32 | a; }
void rnd_stir(const void *p, unsigned n)
{
    struct sha s;
    uint64_t t = tsc();
    sha_start(&s);
    sha_add(&s, pool, 20);
    sha_add(&s, &t, 8);
    sha_add(&s, &pool_n, 4);
    if (n) sha_add(&s, p, n);
    sha_end(&s, pool);
    pool_n++;
}
void rnd_bytes(u8 *out, unsigned n)
{
    while (n) {
        u8 h[20];
        unsigned k = n < 20 ? n : 20;
        for (int i = 0; i < 16; i++) { udelay(1); rnd_stir(0, 0); }
        sha1(pool, 20, h);                      /* (the pool itself isn't shown) */
        rnd_stir("out", 3);
        memcpy(out, h, k);
        out += k; n -= k;
    }
}

/* ---- the handshake ---- */
/* EAPOL-Key, from the EAPOL header: offsets */
enum { O_VER = 0, O_TYPE = 1, O_LEN = 2, O_DESC = 4, O_INFO = 5, O_KEYLEN = 7, O_REPLAY = 9, O_NONCE = 17, O_RSC = 65,
       O_MIC = 81, O_DLEN = 97, O_DATA = 99 };
enum { I_VER = 7, I_PAIR = 0x8, I_INSTALL = 0x40, I_ACK = 0x80, I_MIC = 0x100, I_SECURE = 0x200, I_ERROR = 0x400,
       I_REQUEST = 0x800, I_ENC = 0x1000 };

void wpa_begin(struct wpa *w)
{
    w->have_replay = w->have_ptk = w->have_tptk = w->installed = 0;
    w->want_ptk = w->want_gtk = 0;
    w->gtk_len = 0;
    w->msg1 = w->msg3 = w->group = w->bad_mic = w->ignored = 0;
    w->why = 0;
    memset(w->ptk, 0, sizeof w->ptk);
    memset(w->tptk, 0, sizeof w->tptk);
    memset(w->gtk, 0, sizeof w->gtk);
}

static unsigned answer(const u8 *ptk, const u8 *e, u8 *out, unsigned info, const u8 *nonce, const u8 *data, unsigned dlen)
{
    u8 mic[20];
    unsigned len = O_DATA + dlen;
    memset(out, 0, len);
    out[O_VER] = e[O_VER] < 2 ? 1 : 2;
    out[O_TYPE] = 3;
    put_be16(out + O_LEN, len - 4);
    out[O_DESC] = 2;
    put_be16(out + O_INFO, info | 2);
    memcpy(out + O_REPLAY, e + O_REPLAY, 8);
    if (nonce) memcpy(out + O_NONCE, nonce, 32);
    put_be16(out + O_DLEN, dlen);
    if (dlen) memcpy(out + O_DATA, data, dlen);
    hmac_sha1(ptk, 16, out, len, mic);
    memcpy(out + O_MIC, mic, 16);
    return len;
}

static int mic_ok(const u8 *ptk, const u8 *e, unsigned len)
{
    u8 t[512], mic[20], d = 0;
    if (len > sizeof t) return 0;
    memcpy(t, e, len);
    memset(t + O_MIC, 0, 16);
    hmac_sha1(ptk, 16, t, len, mic);
    for (int i = 0; i < 16; i++) d |= mic[i] ^ e[O_MIC + i];
    return d == 0;
}

/* the key data, decrypted: the group key, and (message 3) the access
   point's RSN element, which must be the one its beacon had */
static int key_data(struct wpa *w, const u8 *e, unsigned dlen, int msg3, u8 *gtk, unsigned *glen, unsigned *gidx)
{
    u8 d[512];
    int rsn = 0;
    *glen = 0;
    if (dlen > sizeof d || aes_unwrap(w->ptk + 16, e + O_DATA, dlen, d)) { w->why = "the group key didn't decrypt"; return -1; }
    dlen -= 8;
    for (unsigned i = 0; i + 2 <= dlen && i + 2 + d[i + 1] <= dlen; i += 2 + d[i + 1]) {
        const u8 *p = d + i;
        if (p[0] == 0xDD && p[1] == 0) break;                   /* padding */
        if (p[0] == 0x30 && !rsn) rsn = p[1] == w->ap_rsn[1] && !memcmp(p, w->ap_rsn, 2 + p[1]) ? 1 : -1;
        if (p[0] == 0xDD && p[1] >= 6 + 16 && !memcmp(p + 2, "\x00\x0f\xac\x01", 4)) {
            unsigned n = p[1] - 6;
            if (n != 16 && n != 32) { w->why = "a group key of an unknown kind"; return -1; }
            memcpy(gtk, p + 8, n);
            *glen = n;
            *gidx = p[6] & 3;
        }
    }
    if (msg3 && rsn != 1) { w->why = "the access point's security changed under way"; return -1; }
    if (!*glen) { w->why = "no group key in the handshake"; return -1; }
    return 0;
}

/* a group key to install, unless it is there already: putting one in again
   would reset its receive counter (the KRACK attack) */
static void take_gtk(struct wpa *w, const u8 *e, const u8 *gtk, unsigned glen, unsigned gidx)
{
    if (w->gtk_len == glen && w->gtk_idx == gidx && !memcmp(w->gtk, gtk, glen)) return;
    memcpy(w->gtk, gtk, glen);
    w->gtk_len = (u8)glen;
    w->gtk_idx = (u8)gidx;
    memcpy(w->rsc, e + O_RSC, 8);
    w->want_gtk = 1;
}

unsigned wpa_rx(struct wpa *w, const u8 *e, unsigned len, u8 *out)
{
    unsigned info, dlen, glen, gidx = 0;
    u8 gtk[32];

    if (len < O_DATA || e[O_TYPE] != 3) { w->ignored++; return 0; }
    if ((unsigned)be16(e + O_LEN) + 4 > len) { w->ignored++; return 0; }
    len = be16(e + O_LEN) + 4;                                  /* (padding off) */
    if (len < O_DATA || len > 512) { w->ignored++; return 0; }
    info = be16(e + O_INFO);
    dlen = be16(e + O_DLEN);
    if (e[O_DESC] != 2 || O_DATA + dlen > len || !(info & I_ACK) || info & (I_ERROR | I_REQUEST)) { w->ignored++; return 0; }
    if ((info & I_VER) != 2) { w->why = "the access point wants a newer kind of handshake"; w->ignored++; return 0; }
    /* replay counters only go up; the ones that count came with a good MIC */
    if (w->have_replay && memcmp(e + O_REPLAY, w->replay, 8) <= 0) { w->ignored++; return 0; }

    if ((info & I_PAIR) && !(info & I_MIC)) {                   /* message 1: its nonce */
        u8 d[76];
        const u8 *n = e + O_NONCE;
        int ka = memcmp(w->aa, w->spa, 6) < 0, kn;
        w->msg1++;
        /* one nonce of ours per nonce of theirs: a repeated message 1 gets the
           same answer. Message 1 proves nothing, so the keys in use stay */
        if (!w->have_tptk || memcmp(w->anonce, n, 32)) {
            rnd_bytes(w->snonce, 32);
            memcpy(w->anonce, n, 32);
            kn = memcmp(n, w->snonce, 32) < 0;
            memcpy(d, ka ? w->aa : w->spa, 6);
            memcpy(d + 6, ka ? w->spa : w->aa, 6);
            memcpy(d + 12, kn ? n : w->snonce, 32);
            memcpy(d + 44, kn ? w->snonce : n, 32);
            prf_sha1(w->pmk, 32, "Pairwise key expansion", d, 76, w->tptk, 48);
            w->have_tptk = 1;
        }
        return answer(w->tptk, e, out, I_PAIR | I_MIC, w->snonce, w->rsn, w->rsn[1] + 2);
    }

    if (!(info & I_MIC)) { w->ignored++; return 0; }
    if (info & I_PAIR) {                                        /* message 3: use the keys */
        u8 was[48];
        int isnew;
        if (!w->have_tptk) { w->ignored++; return 0; }
        if (!mic_ok(w->tptk, e, len)) { w->bad_mic++; return 0; }
        if (!(info & I_INSTALL) || !(info & I_ENC) || memcmp(e + O_NONCE, w->anonce, 32)) { w->ignored++; return 0; }
        memcpy(was, w->ptk, 48);
        isnew = !w->have_ptk || memcmp(was, w->tptk, 48);
        memcpy(w->ptk, w->tptk, 48);
        if (key_data(w, e, dlen, 1, gtk, &glen, &gidx)) { memcpy(w->ptk, was, 48); return 0; }
        w->have_ptk = 1;
        memcpy(w->replay, e + O_REPLAY, 8);
        w->have_replay = 1;
        w->msg3++;
        if (isnew) { w->want_ptk = 1; w->installed = 1; }       /* (once: KRACK again) */
        take_gtk(w, e, gtk, glen, gidx);
        return answer(w->ptk, e, out, I_PAIR | I_MIC | I_SECURE, 0, 0, 0);
    }
    /* the group key changes (routers do it every hour or so) */
    if (!(info & I_ENC) || !w->installed) { w->ignored++; return 0; }
    if (!mic_ok(w->ptk, e, len)) { w->bad_mic++; return 0; }
    if (key_data(w, e, dlen, 0, gtk, &glen, &gidx)) return 0;
    memcpy(w->replay, e + O_REPLAY, 8);
    w->group++;
    take_gtk(w, e, gtk, glen, gidx);
    return answer(w->ptk, e, out, I_MIC | I_SECURE, 0, 0, 0);
}
