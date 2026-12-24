/* BCM43XX.VMD: the message rings between us and the card's firmware, and the
   commands that go through them. From Linux brcmfmac msgbuf.c, commonring.c,
   fwil.c and pcie.c's ring set-up (Copyright (c) 2014 Broadcom Corporation,
   ISC licence). See bcm.h.

   Host to dongle: commands (R_H2D_CTL), empty receive buffers (R_H2D_RXPOST)
   and a "flow ring" of frames to send. Dongle to host: command answers and
   events (R_D2H_CTL), sent frames (R_D2H_TX), received ones (R_D2H_RX).
   In station mode one flow ring carries everything (Linux keeps one per
   priority; DOS has none). */
#include "bcm.h"

enum {
    T_GEN_STATUS = 0x1, T_RING_STATUS = 0x2, T_FLOW_CREATE = 0x3, T_FLOW_CREATE_DONE = 0x4,
    T_FLOW_DELETE_DONE = 0x6, T_IOCTL = 0x9, T_IOCTL_ACK = 0xA, T_IOCBUF_POST = 0xB, T_IOCTL_DONE = 0xC,
    T_EVBUF_POST = 0xD, T_EVENT = 0xE, T_TX_POST = 0xF, T_TX_STATUS = 0x10, T_RXBUF_POST = 0x11,
    T_RX_DONE = 0x12, T_H2D_MB = 0x23, T_D2H_MB = 0x24,
};
#define IOCTL_PKTID     0xFFFE
#define TX_IOCTL_MAX    1518
#define FLOW_ID         2                       /* the first flow ring's number */

struct addr { u32 lo, hi; };
struct hdr { u8 type, ifidx, flags, rsvd; u32 id; };
struct done { struct hdr h; u16 status, ring; };
struct m_ioctl { struct hdr h; u32 cmd; u16 seq, inlen, outlen, r[3]; struct addr buf; u32 r2[2]; };
struct m_tx { struct hdr h; u8 eth[14], flags, segs; struct addr meta, data; u16 metalen, len; u32 r; };
struct m_rxpost { struct hdr h; u16 metalen, len; u32 r; struct addr meta, data; };
struct m_ctlbuf { struct hdr h; u16 len, r[3]; struct addr buf; u32 r2[4]; };
struct m_flow { struct hdr h; u8 da[6], sa[6], tid, ifflags; u16 ring; u8 tc, prio; u16 intr, items, item; struct addr buf; };
struct m_mb { struct hdr h; u32 data, r[7]; };
struct d_event { struct done d; u16 len, seq, r[4]; };
struct d_ioctl { struct done d; u16 len, seq; u32 cmd, r; };
struct d_rx { struct done d; u16 metalen, len, offset, flags; u32 st0, st1, r; };
struct d_mb { struct done d; u32 data, r[2]; };
_Static_assert(sizeof(struct m_ioctl) == 40, "ioctl");
_Static_assert(sizeof(struct m_tx) == FLOW_ITEM, "tx");
_Static_assert(sizeof(struct m_rxpost) == 32, "rxpost");
_Static_assert(sizeof(struct m_ctlbuf) == 40, "ctlbuf");
_Static_assert(sizeof(struct m_flow) == 40, "flow");
_Static_assert(sizeof(struct m_mb) == 40, "mb");
_Static_assert(sizeof(struct d_event) == 24, "event");
_Static_assert(sizeof(struct d_ioctl) == 24, "ioctl done");
_Static_assert(sizeof(struct d_rx) == 32, "rx");

static u32 bus(const void *p) { return (u32)(uintptr_t)p; }     /* identity-mapped, below 4 GB */

/* ---- the shared indices ---- */
static u16 idx_get(struct bcm *b, u32 at) { return b->idx_sz ? *(volatile u16 *)(b->idxbuf + at) : tcm16(b, at); }
static void idx_put(struct bcm *b, u32 at, u16 v)
{
    barrier();
    if (b->idx_sz) *(volatile u16 *)(b->idxbuf + at) = v; else tcm16w(b, at, v);
    barrier();
}

/* room for a message to the chip (0: full), and telling it
   (brcmf_commonring_reserve_for_write, _write_complete) */
static void *put(struct bcm *b, struct ring *r)
{
    u16 next = r->w + 1 == r->depth ? 0 : r->w + 1;
    void *p;
    if (next == r->r) r->r = idx_get(b, r->r_idx);
    if (next == r->r || r->r >= r->depth) return 0;
    p = r->buf + (u32)r->w * r->item;
    memset(p, 0, r->item);
    r->w = next;
    return p;
}
static void tell(struct bcm *b, struct ring *r) { idx_put(b, r->w_idx, r->w); bcm_doorbell(b); }

/* ---- set-up (brcmf_pcie_init_ringbuffers, _init_scratchbuffers) ---- */
static int alloc(u8 **p, u32 n)
{
    if (!*p) *p = K->page_alloc((n + 4095) & ~4095u); else memset(*p, 0, n);
    return *p != 0;
}

static void post_rx(struct bcm *b);
static void post_ctl(struct bcm *b);

int bcm_rings_init(struct bcm *b)
{
    static const u16 depth[NCOMMON] = { 64, 2048, 64, 1024, 2048 };
    u16 item[NCOMMON] = { 40, 32, 24, 16, 32 };
    u32 at = b->ringinfo, mem, hw, hr, dw, dr, step;
    unsigned nsub, ncomp;

    if (!at || at + 60 > b->tcm_len) { LOG("no ring information from the firmware\n"); return E_IO; }
    if (b->shver >= 7) { item[R_D2H_TX] = 24; item[R_D2H_RX] = 40; }
    mem = tcm32(b, at);
    if (b->shver >= 6) { nsub = tcm16(b, at + 54); ncomp = tcm16(b, at + 56); }
    else { nsub = tcm16(b, at + 52); ncomp = 3; }
    if (nsub < 3 || nsub > 514 || ncomp < 3 || ncomp > 514 || mem + NCOMMON * 16 > b->tcm_len) {
        LOG("odd ring numbers from the firmware: %u, %u\n", nsub, ncomp);
        return E_IO;
    }
    if (b->idx_sz) {
        u32 n = (nsub + ncomp) * b->idx_sz * 2;
        if (b->idxbuf && b->idxbuf_len < n) { K->page_free(b->idxbuf, (b->idxbuf_len + 4095) & ~4095u); b->idxbuf = 0; }
        if (!alloc(&b->idxbuf, n)) return E_NOMEM;
        b->idxbuf_len = n;
        step = b->idx_sz;
        hw = 0; hr = hw + nsub * step; dw = hr + nsub * step; dr = dw + ncomp * step;
        for (int i = 0; i < 4; i++) {
            u32 a[4] = { hw, hr, dw, dr };
            tcm32w(b, at + 20 + 8 * i, bus(b->idxbuf) + a[i]);
            tcm32w(b, at + 24 + 8 * i, 0);
        }
    } else {
        step = 4;
        hw = tcm32(b, at + 4); hr = tcm32(b, at + 8); dw = tcm32(b, at + 12); dr = tcm32(b, at + 16);
        if (hw + nsub * 4 > b->tcm_len || hr + nsub * 4 > b->tcm_len || dw + ncomp * 4 > b->tcm_len || dr + ncomp * 4 > b->tcm_len) {
            LOG("ring indices outside the chip's memory\n");
            return E_IO;
        }
    }
    for (int i = 0; i < NCOMMON; i++) {
        struct ring *r = &b->ring[i];
        u32 d = mem + 16 * i;
        /* (the memory is kept between restarts: for the larger items) */
        if (!alloc(&r->buf, depth[i] * (item[i] > 24 ? 40 : 24))) return E_NOMEM;
        r->depth = depth[i]; r->item = item[i]; r->r = r->w = 0;
        tcm32w(b, d + 8, bus(r->buf));
        tcm32w(b, d + 12, 0);
        tcm16w(b, d + 4, r->depth);
        tcm16w(b, d + 6, r->item);
        if (i < 2) { r->w_idx = hw + i * step; r->r_idx = hr + i * step; }
        else { r->w_idx = dw + (i - 2) * step; r->r_idx = dr + (i - 2) * step; }
        idx_put(b, r->r_idx, 0);
        idx_put(b, r->w_idx, 0);
    }
    if (!alloc(&b->flow.buf, FLOW_ITEMS * FLOW_ITEM)) return E_NOMEM;
    b->flow.depth = FLOW_ITEMS; b->flow.item = FLOW_ITEM; b->flow.r = b->flow.w = 0;
    b->flow.w_idx = hw + FLOW_ID * step; b->flow.r_idx = hr + FLOW_ID * step;
    b->flow_state = FLOW_NONE;

    if (!alloc((u8 **)&b->scratch, 8) || !alloc((u8 **)&b->ringupd, 1024)) return E_NOMEM;
    tcm32w(b, b->shared + 56, bus(b->scratch)); tcm32w(b, b->shared + 60, 0);
    tcm32w(b, b->shared + 52, 8);
    tcm32w(b, b->shared + 68, bus(b->ringupd)); tcm32w(b, b->shared + 72, 0);
    tcm32w(b, b->shared + 64, 1024);

    if (!alloc(&b->rxmem, NRXBUF * RXBUF_SIZE) || !alloc(&b->ctlmem, (NEVBUF + NIOCBUF) * CTLBUF_SIZE) ||
        !alloc(&b->txmem, NTXBUF * TXBUF_SIZE) || !alloc(&b->iocbuf, 2048)) return E_NOMEM;
    memset(b->rx_out, 0, sizeof b->rx_out);
    memset(b->tx_used, 0, sizeof b->tx_used);
    memset(b->tx_eapol, 0, sizeof b->tx_eapol);
    b->nrx = b->nev = b->nioc = b->tx_wait = b->tx_next = 0;
    b->eapol_out = 0;
    post_rx(b);
    post_ctl(b);
    return 0;
}

/* ---- empty buffers for the chip (brcmf_msgbuf_rxbuf_data_post, _ctrl_post) ---- */
static void post_rx(struct bcm *b)
{
    int any = 0;
    for (unsigned i = 0; i < b->max_rxpost && b->nrx < b->max_rxpost; i++) {
        struct m_rxpost *m;
        if (b->rx_out[ID_RX + i]) continue;
        if (!(m = put(b, &b->ring[R_H2D_RXPOST]))) break;
        m->h.type = T_RXBUF_POST;
        m->h.id = ID_RX + i;
        m->len = RXBUF_SIZE;
        m->data.lo = bus(b->rxmem + i * RXBUF_SIZE);
        b->rx_out[ID_RX + i] = 1;
        b->nrx++;
        any = 1;
    }
    if (any) tell(b, &b->ring[R_H2D_RXPOST]);
}
static void post_ctl(struct bcm *b)
{
    int any = 0;
    for (unsigned i = 0; i < NEVBUF + NIOCBUF; i++) {
        struct m_ctlbuf *m;
        if (b->rx_out[ID_EV + i]) continue;
        if (!(m = put(b, &b->ring[R_H2D_CTL]))) break;
        m->h.type = i < NEVBUF ? T_EVBUF_POST : T_IOCBUF_POST;
        m->h.id = ID_EV + i;
        m->len = CTLBUF_SIZE;
        m->buf.lo = bus(b->ctlmem + i * CTLBUF_SIZE);
        b->rx_out[ID_EV + i] = 1;
        any = 1;
    }
    if (any) tell(b, &b->ring[R_H2D_CTL]);
}

/* ---- sending ---- */
static void flow_ask(struct bcm *b, const u8 *frame)
{
    struct m_flow *m = put(b, &b->ring[R_H2D_CTL]);
    if (!m) return;
    b->flow.r = b->flow.w = 0;
    idx_put(b, b->flow.r_idx, 0);
    idx_put(b, b->flow.w_idx, 0);
    m->h.type = T_FLOW_CREATE;
    memcpy(m->da, frame, 6);
    memcpy(m->sa, frame + 6, 6);
    m->ring = FLOW_ID;
    m->items = FLOW_ITEMS;
    m->item = FLOW_ITEM;
    m->buf.lo = bus(b->flow.buf);
    b->flow_state = FLOW_ASKED;
    tell(b, &b->ring[R_H2D_CTL]);
}

/* the frames waiting, to the flow ring (brcmf_msgbuf_txflow) */
static void flow_push(struct bcm *b)
{
    unsigned done = 0;
    if (b->flow_state != FLOW_OPEN) return;
    while (done < b->tx_wait) {
        unsigned s = b->tx_fifo[done];
        u8 *f = b->txmem + s * TXBUF_SIZE;
        struct m_tx *m = put(b, &b->flow);
        if (!m) break;
        m->h.type = T_TX_POST;
        m->h.id = s + 1;
        m->flags = 1;                           /* an 802.3 frame, priority 0 */
        m->segs = 1;
        memcpy(m->eth, f, 14);
        m->len = b->tx_len[s] - 14;
        m->data.lo = bus(f + 14);
        b->tx_used[s] = 2;
        done++;
    }
    if (!done) return;
    b->tx_wait -= done;
    memmove(b->tx_fifo, b->tx_fifo + done, b->tx_wait);
    tell(b, &b->flow);
}

int bcm_tx(struct bcm *b, const u8 *frame, unsigned len, int eapol)
{
    unsigned s, i;
    if (!b->alive || b->dead || len < 14 || len > 1514) return 0;
    for (i = 0; i < NTXBUF; i++) {
        s = (b->tx_next + i) % NTXBUF;
        if (!b->tx_used[s]) break;
    }
    if (i == NTXBUF) { b->tx_refused++; return 0; }
    b->tx_next = (s + 1) % NTXBUF;
    memcpy(b->txmem + s * TXBUF_SIZE, frame, len);
    b->tx_len[s] = (u16)len;
    b->tx_used[s] = 1;
    b->tx_eapol[s] = (u8)eapol;
    if (eapol) b->eapol_out++;
    b->tx_fifo[b->tx_wait++] = (u8)s;
    b->tx_frames++;
    if (b->flow_state == FLOW_NONE) flow_ask(b, frame);
    flow_push(b);
    return 1;
}

int bcm_h2d_mb(struct bcm *b, u32 data)
{
    struct m_mb *m = put(b, &b->ring[R_H2D_CTL]);
    if (!m) return E_IO;
    m->h.type = T_H2D_MB;
    m->h.ifidx = 0xFF;
    m->data = data;
    tell(b, &b->ring[R_H2D_CTL]);
    return 0;
}

/* ---- receiving (brcmf_msgbuf_process_msgtype) ---- */
/* the buffer with this ID, back from the chip (0: not one it had) */
static u8 *taken(struct bcm *b, u32 id, unsigned from, unsigned to)
{
    if (id < from || id >= to || !b->rx_out[id]) { b->rx_bad++; return 0; }
    b->rx_out[id] = 0;
    return id < ID_EV ? b->rxmem + (id - ID_RX) * RXBUF_SIZE : b->ctlmem + (id - ID_EV) * CTLBUF_SIZE;
}

static void message(struct bcm *b, const void *msg)
{
    const struct done *d = msg;
    u8 *p;
    switch (d->h.type) {
    case T_RX_DONE: {
        const struct d_rx *m = msg;
        unsigned off = m->offset ? m->offset : b->rx_dataoffset;
        p = taken(b, d->h.id, ID_RX, ID_EV);
        if (!p) break;
        b->nrx--;
        if ((m->flags & 7) == 2 || m->len < 14 || off + m->len > RXBUF_SIZE) { b->rx_bad++; break; }   /* 802.11 or broken */
        bcm_rx_eth(b, p + off, m->len);
        break; }
    case T_TX_STATUS: {
        u32 s = d->h.id - 1;
        if (s >= NTXBUF || b->tx_used[s] != 2) break;
        b->tx_used[s] = 0;
        if (b->tx_eapol[s]) { b->tx_eapol[s] = 0; b->eapol_out--; }
        break; }
    case T_EVENT: {
        const struct d_event *m = msg;
        p = taken(b, d->h.id, ID_EV, ID_IOC);
        if (p && b->rx_dataoffset + m->len <= CTLBUF_SIZE) { b->events++; bcm_event(b, p + b->rx_dataoffset, m->len); }
        break; }
    case T_IOCTL_DONE: {
        const struct d_ioctl *m = msg;
        p = taken(b, d->h.id, ID_IOC, ID_END);
        /* (an answer to one we gave up on: not this one's) */
        if (!p || !b->in_ioctl || m->seq != b->ioc_seq) break;
        b->ioc_status = (int16_t)d->status;
        b->ioc_len = m->len;
        b->ioc_id = d->h.id;
        b->ioc_done = 1;
        break; }
    case T_FLOW_CREATE_DONE:
        if (d->ring != FLOW_ID) break;
        if (d->status) {
            LOG("the firmware refused the send ring (%d)\n", (int16_t)d->status);
            b->flow_state = FLOW_NONE;
            for (unsigned i = 0; i < b->tx_wait; i++) {
                unsigned s = b->tx_fifo[i];
                b->tx_used[s] = 0;
                if (b->tx_eapol[s]) { b->tx_eapol[s] = 0; b->eapol_out--; }
            }
            b->tx_wait = 0;
        } else b->flow_state = FLOW_OPEN;
        break;
    case T_GEN_STATUS: case T_RING_STATUS:
        if (d->status) LOG("the firmware reports an error on ring %u: %d\n", d->ring, (int16_t)d->status);
        break;
    case T_D2H_MB:
        bcm_mbdata(b, ((const struct d_mb *)msg)->data);
        break;
    case T_IOCTL_ACK: case T_FLOW_DELETE_DONE:
        break;
    default:
        b->rx_bad++;
    }
}

/* brcmf_msgbuf_process_rx */
static void drain(struct bcm *b, struct ring *r, int max)
{
    u8 msg[40];
    u16 w = idx_get(b, r->w_idx);
    if (w >= r->depth) { b->rx_bad++; return; }
    if (r->r == w) return;
    barrier();
    while (r->r != w && max--) {
        /* (rx_dataoffset: some firmware puts it before the message too) */
        unsigned off = b->rx_dataoffset < r->item ? b->rx_dataoffset : 0;
        memcpy(msg, r->buf + (u32)r->r * r->item + off, r->item - off);
        if (++r->r == r->depth) r->r = 0;
        message(b, msg);
    }
    idx_put(b, r->r_idx, r->r);
}

int bcm_poll(struct bcm *b)
{
    if (!b->alive) return -1;
    if (bcm_check_mb(b)) return -1;
    drain(b, &b->ring[R_D2H_RX], 256);
    drain(b, &b->ring[R_D2H_TX], 256);
    drain(b, &b->ring[R_D2H_CTL], 64);
    if (b->nrx + 32 <= b->max_rxpost || b->nrx < 8) post_rx(b);
    post_ctl(b);
    if (b->tx_wait) flow_push(b);
    return 0;
}

/* ---- commands (brcmf_msgbuf_tx_ioctl, _query_dcmd). The answer is waited
   for here: a few milliseconds at most when all is well. ---- */
int bcm_ioctl(struct bcm *b, u32 cmd, void *buf, u32 len)
{
    struct m_ioctl *m;
    unsigned in = len < TX_IOCTL_MAX ? len : TX_IOCTL_MAX;
    if (!b->alive || b->dead || b->in_ioctl) return E_IO;
    if (len > CTLBUF_SIZE) return E_BAD;
    if (!(m = put(b, &b->ring[R_H2D_CTL]))) return E_IO;
    b->in_ioctl = 1;
    b->ioc_done = 0;
    b->ioc_seq++;
    m->h.type = T_IOCTL;
    m->h.id = IOCTL_PKTID;
    m->cmd = cmd;
    m->seq = b->ioc_seq;
    m->inlen = (u16)in;
    m->outlen = (u16)len;
    m->buf.lo = bus(b->iocbuf);
    memset(b->iocbuf, 0, TX_IOCTL_MAX);
    if (buf && in) memcpy(b->iocbuf, buf, in);
    tell(b, &b->ring[R_H2D_CTL]);
    for (int us = 0; !b->ioc_done && us < 2000000; us += 20) {
        wait_us(20);
        if (bcm_poll(b) || b->dead) break;
    }
    b->in_ioctl = 0;
    if (!b->ioc_done) {
        if (!b->dead) {
            LOG("no answer to command %u: the firmware hangs\n", cmd);
            b->dead = 1;
            bcm_console(b, 20);
        }
        return E_TIMEOUT;
    }
    if (buf && b->ioc_len) {
        const u8 *p = b->ctlmem + (b->ioc_id - ID_EV) * CTLBUF_SIZE;
        memcpy(buf, p, b->ioc_len < len ? b->ioc_len : len);
    }
    b->fwerr = b->ioc_status;
    return b->ioc_status < 0 ? E_FW : 0;
}

int bcm_set_int(struct bcm *b, u32 cmd, u32 v) { return bcm_ioctl(b, cmd, &v, 4); }

/* named variables: the name, a NUL, the value (fwil.c) */
static u8 vbuf[CTLBUF_SIZE];
#define C_GET_VAR 262
#define C_SET_VAR 263
int bcm_iovar_set(struct bcm *b, const char *name, const void *data, u32 len)
{
    u32 n = strlen(name) + 1;
    if (n + len > sizeof vbuf) return E_BAD;
    memcpy(vbuf, name, n);
    if (len) memcpy(vbuf + n, data, len);
    return bcm_ioctl(b, C_SET_VAR, vbuf, n + len);
}
int bcm_iovar_get(struct bcm *b, const char *name, void *data, u32 len)
{
    u32 n = strlen(name) + 1;
    int e;
    if (n + len > sizeof vbuf) return E_BAD;
    memcpy(vbuf, name, n);
    memcpy(vbuf + n, data, len);
    e = bcm_ioctl(b, C_GET_VAR, vbuf, n + len);
    if (!e) memcpy(data, vbuf, len);
    return e;
}
int bcm_iovar_int(struct bcm *b, const char *name, u32 v) { return bcm_iovar_set(b, name, &v, 4); }
