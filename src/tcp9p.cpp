// TCP for VMDOSNET's 9P over the network (fs9p.cpp): a small TCP client run
// by vmdos itself on the PC's network card, as IPXNET runs UDP. VMDOSNET.EXE
// does the setup with the DOS TCP/IP stack (net/: the addresses from DHCP,
// DNS, the next hop's MAC, IPv4 or IPv6) and hands that over; nothing stays
// resident in DOS.
//
// The same connections serve DOS programs directly (sock_api, INT 2Fh
// AX=564Eh BL=13-18: SSH.EXE, SFTP.EXE, SCP.EXE): they give the addresses
// and the next hop, vmdos finds its MAC (ARP / neighbor solicitation) and
// runs the connection; and one UDP question and answer at a time, for DNS.
//
// One connection per host share. Polled: fs9p sends a request, then pumps
// (tcp9p_pump) until the answers are in, with the card polled from here.
// Segments come in order or are dropped (a duplicate ACK asks again);
// what we sent is kept until acknowledged and sent again after a timeout
// or three duplicate ACKs. Frames for us are taken out of the card's
// stream before DOS's packet driver queue (net.cpp), so DOS's own TCP/IP
// can run with the same address at the same time; ARP and IPv6 neighbor
// solicitations for our addresses are answered here, since nothing in DOS
// may be listening.
//
// Ports can also be listened on, IPv4 (tcp9p_listen: the remote prompt,
// remote.cpp; sock_api BL=19-21: DOS programs, as DOSBox's serial nullmodem
// and modem): a SYN to DOS's address there opens a connection (SYN_RCVD,
// then OPEN once our SYN-ACK is acknowledged) that tcp9p_accept hands over
// for that port; ARP for DOS's address is answered meanwhile.
#include "net.hpp"
#include "tcp9p.hpp"

extern "C" int net_guest_addr(uint8_t* mac, uint8_t* ip, int* prefix);

namespace {

const int NCONN = 16, RXQ = 128;           // buffers are taken when a connection first opens
const u32 TXBUF = 512 * 1024, RXBUF = 320 * 1024;
enum { CLOSED, SYN_SENT, OPEN, DEAD, SYN_RCVD };
enum { F_FIN = 1, F_SYN = 2, F_RST = 4, F_PSH = 8, F_ACK = 16 };

struct Conn {
    int state;
    Tcp9pCfg c;
    u32 iss, snd_una, snd_nxt, rcv_nxt, tx_base, tx_len, rx_len;
    u32 progress, rto;
    u16 peer_win, mss, dupacks;
    bool need_ack;
    bool reset;                                // the server reset it (or refused it)
    bool api;                                  // opened by a DOS program (sock_api)
    u32 api_seen;                              // its last call about it (ticks)
    bool peer_mac;                             // hop_mac from the server's segments (IPv6)
    bool passive, accept_pending;              // opened by a SYN to the listened port; not handed over yet
    u32 born;                                  // SYN_RCVD since (ticks)
    u8 *tx, *rx;
};
Conn conns[NCONN];
int nactive;
u8* rxq;                                       // frames for us, taken from the card's stream
u16 rxq_len[RXQ];
int rxq_head, rxq_n;
u32 dropped;
int logging = -1;
// The ports listened on: the remote prompt's (api false), DOS programs' (api)
const int NLISTEN = 4;
struct Listener { u16 port; bool api; u8 my4[4]; u32 api_seen; };   // my4: 0 = DOS's as net.cpp saw it
Listener listeners[NLISTEN];
int nlisten;
Listener* listener_of(u16 port)
{
    for (auto& l : listeners) if (l.port && l.port == port) return &l;
    return 0;
}
void listen_drop(Listener& l);

bool dos_addr(u8* ip4)                         // DOS's IPv4 address, as net.cpp saw it go by
{
    u8 mac[6];
    int prefix;
    return net_guest_addr(mac, ip4, &prefix) && (ip4[0] | ip4[1] | ip4[2] | ip4[3]);
}

bool log_on()
{
    if (logging < 0) {
        const char* p = strstr(cmdline, "tcplog");
        logging = !p ? 0 : p[6] == '=' && p[7] == '2' ? 2 : 1;   // tcplog=2: every segment too
    }
    return logging;
}
#define tlog2(...) do { if (log_on() && logging == 2) kprintf(__VA_ARGS__); } while (0)
#define tlog(...) do { if (log_on()) kprintf(__VA_ARGS__); } while (0)

inline bool zero(const u8* p, int n) { while (n--) if (*p++) return false; return true; }

// MACs seen in ARP and neighbor advertisements (for next hops not yet known)
struct Nb { u8 fam, ip[16], mac[6]; };
Nb nbc[8];
int nbc_next;

void nb_learn(int fam, const u8* ip, const u8* mac)
{
    int n = fam == 4 ? 4 : 16, i;
    if (zero(ip, n) || (mac[0] & 1)) return;
    for (i = 0; i < 8; i++) if (nbc[i].fam == fam && !memcmp(nbc[i].ip, ip, n)) break;
    if (i == 8) { i = nbc_next++ % 8; nbc[i].fam = (u8)fam; memset(nbc[i].ip, 0, 16); memcpy(nbc[i].ip, ip, n); }
    memcpy(nbc[i].mac, mac, 6);
}

bool nb_find(int fam, const u8* ip, u8* mac)
{
    int n = fam == 4 ? 4 : 16;
    for (auto& e : nbc) if (e.fam == fam && !memcmp(e.ip, ip, n)) { memcpy(mac, e.mac, 6); return true; }
    return false;
}

// A UDP answer awaited (sock_api's DNS question)
struct UdpWait { bool on, done; int fam; u8 src[16]; u16 sport, dport; u8* buf; u32 room, len; } uw;
// While it's asked: its addresses, which ARP and neighbor solicitations get
// answers for (the server's answer can't reach us if its router can't find us)
const Tcp9pCfg* udp_cfg;
inline u32 g32(const u8* p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
inline void p32(u8* p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }
inline int sdiff(u32 a, u32 b) { return (int)(a - b); }

u16 csum_add(u32 s, const u8* p, unsigned n)
{
    while (n > 1) { s += (p[0] << 8) | p[1]; p += 2; n -= 2; }
    if (n) s += p[0] << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (u16)s;
}

void send_frame(u8* f, unsigned len)
{
    if (len < 60) { memset(f + len, 0, 60 - len); len = 60; }
    net_wire_send(f, len);
}

// A segment: flags, len bytes from the send buffer at seq (SYN: our MSS option).
void segment(Conn& k, u8 flags, u32 seq, const u8* data, unsigned len)
{
    static u8 f[net::FRAME_MAX];
    const Tcp9pCfg& c = k.c;
    memcpy(f, c.hop_mac, 6);
    memcpy(f + 6, net_cur_mac(), 6);
    unsigned opt = (flags & F_SYN) ? 4 : 0, th = 20 + opt;
    u8 *ip = f + 14, *t;
    u32 ps;                                    // pseudo-header sum
    if (c.family == 4) {
        f[12] = 0x08; f[13] = 0x00;
        static u16 ident;
        unsigned tot = 20 + th + len;
        ip[0] = 0x45; ip[1] = 0; ip[2] = (u8)(tot >> 8); ip[3] = (u8)tot;
        ident++; ip[4] = (u8)(ident >> 8); ip[5] = (u8)ident;
        ip[6] = 0x40; ip[7] = 0;               // don't fragment
        ip[8] = 64; ip[9] = 6; ip[10] = ip[11] = 0;
        memcpy(ip + 12, c.my4, 4);
        memcpy(ip + 16, c.server, 4);
        u16 s = ~csum_add(0, ip, 20);
        ip[10] = (u8)(s >> 8); ip[11] = (u8)s;
        t = ip + 20;
        ps = csum_add(0, ip + 12, 8) + 6 + th + len;
    } else {
        f[12] = 0x86; f[13] = 0xDD;
        ip[0] = 0x60; ip[1] = ip[2] = ip[3] = 0;
        ip[4] = (u8)((th + len) >> 8); ip[5] = (u8)(th + len);
        ip[6] = 6; ip[7] = 64;
        bool ll = c.server[0] == 0xFE && (c.server[1] & 0xC0) == 0x80;
        memcpy(ip + 8, ll || zero(c.my6, 16) ? c.my6ll : c.my6, 16);
        memcpy(ip + 24, c.server, 16);
        t = ip + 40;
        ps = csum_add(0, ip + 8, 32) + 6 + th + len;
    }
    t[0] = (u8)(c.local_port >> 8); t[1] = (u8)c.local_port;
    t[2] = (u8)(c.port >> 8); t[3] = (u8)c.port;
    p32(t + 4, seq);
    p32(t + 8, (flags & F_ACK) ? k.rcv_nxt : 0);
    t[12] = (u8)((th / 4) << 4);
    t[13] = flags;
    u32 room = RXBUF - k.rx_len;
    u16 win = room > 65535 ? 65535 : (u16)room;
    t[14] = (u8)(win >> 8); t[15] = (u8)win;
    t[16] = t[17] = t[18] = t[19] = 0;
    if (opt) {                                 // MSS
        u16 mss = c.family == 4 ? 1460 : 1440;
        t[20] = 2; t[21] = 4; t[22] = (u8)(mss >> 8); t[23] = (u8)mss;
    }
    if (len) memcpy(t + th, data, len);
    u16 s = ~csum_add(ps, t, th + len);
    t[16] = (u8)(s >> 8); t[17] = (u8)s;
    tlog2("tcp: out flags %02x seq %u ack %u len %u to %02x:%02x:%02x:%02x:%02x:%02x\n", flags, seq - k.iss,
          (flags & F_ACK) ? k.rcv_nxt : 0, len, f[0], f[1], f[2], f[3], f[4], f[5]);
    send_frame(f, (unsigned)(t - f) + th + len);
    if (flags & F_ACK) k.need_ack = false;
}

// Who has the next hop (IPv4: ARP; IPv6: a neighbor solicitation)?
void ask_hop(const Tcp9pCfg& c)
{
    static u8 o[net::FRAME_MAX];
    const u8* me = net_cur_mac();
    struct { const Tcp9pCfg& c; } k = { c };
    if (k.c.family == 4) {
        if (zero(k.c.hop4, 4)) return;
        memset(o, 0xFF, 6); memcpy(o + 6, me, 6);
        o[12] = 0x08; o[13] = 0x06; o[14] = 0; o[15] = 1; o[16] = 0x08; o[17] = 0; o[18] = 6; o[19] = 4;
        o[20] = 0; o[21] = 1;
        memcpy(o + 22, me, 6); memcpy(o + 28, k.c.my4, 4);
        memset(o + 32, 0, 6); memcpy(o + 38, k.c.hop4, 4);
        send_frame(o, 42);
    } else {                                   // a neighbor solicitation, to its solicited-node group
        if (zero(k.c.hop6, 16)) return;
        const u8* t = k.c.hop6;
        o[0] = 0x33; o[1] = 0x33; o[2] = 0xFF; o[3] = t[13]; o[4] = t[14]; o[5] = t[15];
        memcpy(o + 6, me, 6);
        o[12] = 0x86; o[13] = 0xDD;
        u8* ip = o + 14;
        ip[0] = 0x60; ip[1] = ip[2] = ip[3] = 0;
        ip[4] = 0; ip[5] = 32; ip[6] = 58; ip[7] = 255;
        // From the global address when there is one, even to a link-local
        // router: it learns our MAC for the address its answers go to, and
        // needn't ask for it by multicast (which a card may not take in).
        memcpy(ip + 8, zero(k.c.my6, 16) ? k.c.my6ll : k.c.my6, 16);
        static const u8 snm[13] = { 0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xFF };
        memcpy(ip + 24, snm, 13); memcpy(ip + 37, t + 13, 3);
        u8* m = ip + 40;
        memset(m, 0, 32);
        m[0] = 135;
        memcpy(m + 8, t, 16);
        m[24] = 1; m[25] = 1; memcpy(m + 26, me, 6);
        u32 s = csum_add(0, ip + 8, 32) + 58 + 32;
        u16 c = ~csum_add(s, m, 32);
        m[2] = (u8)(c >> 8); m[3] = (u8)c;
        send_frame(o, 14 + 40 + 32);
    }
}

// ARP and IPv6 neighbor solicitations for our addresses; ARP answers from the next hop.
void neighbors(const u8* f, unsigned len)
{
    const u8* me = net_cur_mac();
    u16 t = (u16)((f[12] << 8) | f[13]);
    static u8 o[net::FRAME_MAX];
    if (t == 0x0806 && len >= 42) {
        nb_learn(4, f + 28, f + 22);
        for (auto& k : conns)                  // not known yet: the SYN goes now
            if (k.state == SYN_SENT && k.c.family == 4 && zero(k.c.hop_mac, 6) && !memcmp(f + 28, k.c.hop4, 4)) {
                memcpy(k.c.hop_mac, f + 22, 6);
                k.progress = ticks - k.rto;
            }
        for (auto& k : conns)                  // the next hop moved?
            if (k.state != CLOSED && k.c.family == 4 && !memcmp(f + 28, k.c.hop4, 4) && memcmp(k.c.hop_mac, f + 22, 6)) {
                memcpy(k.c.hop_mac, f + 22, 6);
                tlog("tcp: the next hop is now %02x:%02x:%02x:%02x:%02x:%02x\n", f[22], f[23], f[24], f[25], f[26], f[27]);
            }
        if (f[20] != 0 || f[21] != 1) return;
        const u8* my = 0;
        for (auto& k : conns) if (k.state != CLOSED && k.c.family == 4 && !memcmp(f + 38, k.c.my4, 4)) my = k.c.my4;
        if (!my && udp_cfg && !memcmp(f + 38, udp_cfg->my4, 4) && !zero(udp_cfg->my4, 4)) my = udp_cfg->my4;
        static u8 dos4[4];
        if (!my && nlisten) {                  // listening: DOS's address (or the one a program gave)
            for (auto& l : listeners)
                if (l.port && !zero(l.my4, 4) && !memcmp(f + 38, l.my4, 4)) my = l.my4;
            if (!my && dos_addr(dos4) && !memcmp(f + 38, dos4, 4)) my = dos4;
        }
        if (!my) return;
        memcpy(o, f + 6, 6); memcpy(o + 6, me, 6);
        memcpy(o + 12, f + 12, 8);
        o[20] = 0; o[21] = 2;
        memcpy(o + 22, me, 6); memcpy(o + 28, my, 4);
        memcpy(o + 32, f + 22, 10);
        send_frame(o, 42);
        return;
    }
    if (t == 0x86DD && len >= 14 + 40 + 24 && f[20] == 58 && f[21] == 255) {
        const u8* target = f + 62;
        if (f[54] == 136) {                    // an advertisement: the next hop's MAC?
            // its target link-layer address option (type 2) follows the target
            const u8* mac = 0;
            for (unsigned o = 78; o + 8 <= len && f[o + 1]; o += f[o + 1] * 8u)
                if (f[o] == 2) { mac = f + o + 2; break; }
            if (!mac) return;
            nb_learn(6, target, mac);
            for (auto& k : conns)
                if (k.state != CLOSED && k.c.family == 6 && !k.peer_mac && !memcmp(target, k.c.hop6, 16)) {
                    if (k.state == SYN_SENT && zero(k.c.hop_mac, 6)) k.progress = ticks - k.rto;
                    if (memcmp(k.c.hop_mac, mac, 6))
                        tlog("tcp: next hop's MAC %02x:%02x:%02x:%02x:%02x:%02x (neighbor advertisement)\n",
                             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
                    memcpy(k.c.hop_mac, mac, 6);
                }
            return;
        }
        if (f[54] != 135 || zero(f + 22, 16)) return;
        bool mine = false;
        for (auto& k : conns)
            if (k.state != CLOSED && k.c.family == 6 &&
                ((!zero(k.c.my6, 16) && !memcmp(target, k.c.my6, 16)) || !memcmp(target, k.c.my6ll, 16))) mine = true;
        if (udp_cfg && ((!zero(udp_cfg->my6, 16) && !memcmp(target, udp_cfg->my6, 16)) ||
                        (!zero(udp_cfg->my6ll, 16) && !memcmp(target, udp_cfg->my6ll, 16)))) mine = true;
        if (!mine) return;
        memcpy(o, f + 6, 6); memcpy(o + 6, me, 6);
        o[12] = 0x86; o[13] = 0xDD;
        u8* ip = o + 14;
        ip[0] = 0x60; ip[1] = ip[2] = ip[3] = 0;
        ip[4] = 0; ip[5] = 32; ip[6] = 58; ip[7] = 255;
        memcpy(ip + 8, target, 16);
        memcpy(ip + 24, f + 22, 16);
        u8* m = ip + 40;
        memset(m, 0, 32);
        m[0] = 136; m[4] = 0x60;               // solicited, override
        memcpy(m + 8, target, 16);
        m[24] = 2; m[25] = 1; memcpy(m + 26, me, 6);
        u32 s = csum_add(0, ip + 8, 32) + 58 + 32;
        u16 c = ~csum_add(s, m, 32);
        m[2] = (u8)(c >> 8); m[3] = (u8)c;
        send_frame(o, 14 + 40 + 32);
    }
}

// The TCP segment in a frame for one of our connections: its index, or -1.
int ours(const u8* f, unsigned len, const u8** tcp, unsigned* tlen)
{
    u16 t = (u16)((f[12] << 8) | f[13]);
    const u8 *ip = f + 14, *src, *dst;
    int family;
    if (t == 0x0800) {
        if (len < 14 + 40 || (ip[0] >> 4) != 4 || ip[9] != 6 || (ip[6] & 0x3F) || ip[7]) return -1;
        unsigned ihl = (ip[0] & 15) * 4u, tot = (unsigned)((ip[2] << 8) | ip[3]);
        if (tot > len - 14 || tot < ihl + 20) return -1;
        family = 4; src = ip + 12; dst = ip + 16; *tcp = ip + ihl; *tlen = tot - ihl;
    } else if (t == 0x86DD) {
        if (len < 14 + 60 || ip[6] != 6) return -1;
        unsigned pl = (unsigned)((ip[4] << 8) | ip[5]);
        if (pl > len - 54 || pl < 20) return -1;
        family = 6; src = ip + 8; dst = ip + 24; *tcp = ip + 40; *tlen = pl;
    } else return -1;
    u16 sport = (u16)(((*tcp)[0] << 8) | (*tcp)[1]), dport = (u16)(((*tcp)[2] << 8) | (*tcp)[3]);
    for (int i = 0; i < NCONN; i++) {
        Conn& k = conns[i];
        if (k.state == CLOSED || k.c.family != family || k.c.port != sport || k.c.local_port != dport) continue;
        if (memcmp(src, k.c.server, family == 4 ? 4 : 16)) continue;
        if (family == 4 && memcmp(dst, k.c.my4, 4)) continue;
        return i;
    }
    return -1;
}

void segment_in(Conn& k, const u8* t, unsigned tl)
{
    unsigned doff = (t[12] >> 4) * 4u;
    if (doff < 20 || doff > tl) return;
    u8 fl = t[13];
    u32 seq = g32(t + 4), ack = g32(t + 8);
    const u8* data = t + doff;
    unsigned n = tl - doff;
    tlog2("tcp: in  flags %02x seq %u ack %u len %u\n", fl, seq - k.rcv_nxt, ack - k.iss, n);
    if (log_on() && (fl & (F_FIN | F_RST | F_SYN))) tlog("tcp: in flags %02x seq %u ack %u len %u (state %d)\n", fl, seq - k.rcv_nxt, ack - k.iss, n, k.state);
    if (fl & F_RST) {
        if (k.state == SYN_SENT && !((fl & F_ACK) && ack == k.iss + 1)) return;
        tlog("tcp: the server reset the connection\n");
        k.state = DEAD;
        k.reset = true;
        return;
    }
    if (k.state == SYN_RCVD) {
        if (fl & F_SYN) { segment(k, F_SYN | F_ACK, k.iss, 0, 0); return; }   // its SYN again: our SYN-ACK was lost
        if (!(fl & F_ACK) || ack != k.iss + 1) return;
        k.state = OPEN;
        k.accept_pending = true;
        k.progress = ticks;
        k.rto = 300;
        tlog("tcp: connection accepted on port %u, mss %u\n", k.c.local_port, k.mss);
        // and on: data may come with the ACK
    }
    if (k.state == SYN_SENT) {
        if ((fl & (F_SYN | F_ACK)) != (F_SYN | F_ACK) || ack != k.iss + 1) return;
        k.rcv_nxt = seq + 1;
        k.snd_una = k.snd_nxt = k.tx_base = ack;
        k.mss = 536;
        for (unsigned i = 20; i + 1 < doff; ) {            // options: the MSS
            u8 o = t[i];
            if (o == 0) break;
            if (o == 1) { i++; continue; }
            if (t[i + 1] < 2) break;
            if (o == 2 && t[i + 1] == 4) k.mss = (u16)((t[i + 2] << 8) | t[i + 3]);
            i += t[i + 1];
        }
        u16 mymss = k.c.family == 4 ? 1460 : 1440;
        if (k.mss > mymss) k.mss = mymss;
        k.peer_win = (u16)((t[14] << 8) | t[15]);
        k.state = OPEN;
        k.progress = ticks;
        k.rto = 300;
        segment(k, F_ACK, k.snd_nxt, 0, 0);
        tlog("tcp: connected, mss %u\n", k.mss);
        return;
    }
    if (k.state != OPEN) return;
    if (fl & F_SYN) {                          // its SYN-ACK again: our ACK was lost
        segment(k, F_ACK, k.snd_nxt, 0, 0);
        return;
    }
    if (fl & F_ACK) {
        if (sdiff(ack, k.snd_una) > 0 && sdiff(ack, k.snd_nxt) <= 0) {
            u32 done = ack - k.snd_una;
            k.snd_una = ack;
            k.progress = ticks;
            k.rto = 300;
            k.dupacks = 0;
            if (k.snd_una == k.tx_base + k.tx_len) { k.tx_base = k.snd_una; k.tx_len = 0; }   // all of it
            (void)done;
        } else if (ack == k.snd_una && !n && k.snd_una != k.snd_nxt && ++k.dupacks == 3) {
            k.snd_nxt = k.snd_una;             // fast retransmit
            k.dupacks = 0;
        }
        k.peer_win = (u16)((t[14] << 8) | t[15]);
    }
    if (n) {
        if (seq == k.rcv_nxt && k.rx_len + n <= RXBUF) {
            memcpy(k.rx + k.rx_len, data, n);
            k.rx_len += n;
            k.rcv_nxt += n;
        }
        k.need_ack = true;                     // (out of order: a duplicate ACK)
    }
    if ((fl & F_FIN) && seq + n == k.rcv_nxt) {
        k.rcv_nxt++;
        segment(k, F_ACK, k.snd_nxt, 0, 0);
        tlog("tcp: the server closed the connection\n");
        k.state = DEAD;
    }
}

// A SYN (no ACK) to a listened port, IPv4: the TCP header in *tcp.
bool listen_syn(const u8* f, unsigned len, const u8** tcp, unsigned* tlen)
{
    if (!nlisten || len < 14 + 40 || f[12] != 0x08 || f[13] != 0x00) return false;
    const u8* ip = f + 14;
    if ((ip[0] >> 4) != 4 || ip[9] != 6 || (ip[6] & 0x3F) || ip[7]) return false;
    unsigned ihl = (ip[0] & 15) * 4u, tot = (unsigned)((ip[2] << 8) | ip[3]);
    if (tot > len - 14 || tot < ihl + 20) return false;
    const u8* t = ip + ihl;
    if (!listener_of((u16)((t[2] << 8) | t[3])) || (t[13] & (F_SYN | F_ACK | F_RST)) != F_SYN) return false;
    *tcp = t; *tlen = tot - ihl;
    return true;
}

int conn_alloc();

// A connection from the SYN in frame f: SYN_RCVD, our SYN-ACK sent.
void passive_open(const u8* f, const u8* t, unsigned tl)
{
    const u8* ip = f + 14;
    u16 listen_port = (u16)((t[2] << 8) | t[3]);
    for (auto& k : conns)                      // its SYN again, before our SYN-ACK got there
        if (k.state == SYN_RCVD && !memcmp(k.c.server, ip + 12, 4) && k.c.port == (u16)((t[0] << 8) | t[1])) {
            segment(k, F_SYN | F_ACK, k.iss, 0, 0);
            return;
        }
    int i = conn_alloc();
    if (i < 0) { tlog("tcp: a connection to port %u refused: none free\n", listen_port); return; }
    Conn& k = conns[i];
    memset(&k.c, 0, sizeof k.c);
    k.c.family = 4;
    memcpy(k.c.hop_mac, f + 6, 6);             // back the way it came (the router, or the host itself)
    memcpy(k.c.server, ip + 12, 4);
    memcpy(k.c.my4, ip + 16, 4);
    k.c.port = (u16)((t[0] << 8) | t[1]);
    k.c.local_port = listen_port;
    k.passive = true;
    k.rcv_nxt = g32(t + 4) + 1;
    k.snd_una = k.iss + 1; k.snd_nxt = k.iss + 1; k.tx_base = k.iss + 1;
    k.mss = 536;
    unsigned doff = (t[12] >> 4) * 4u;
    for (unsigned o = 20; o + 1 < doff && o + 1 < tl; ) {   // its MSS
        if (t[o] == 0) break;
        if (t[o] == 1) { o++; continue; }
        if (t[o + 1] < 2) break;
        if (t[o] == 2 && t[o + 1] == 4) k.mss = (u16)((t[o + 2] << 8) | t[o + 3]);
        o += t[o + 1];
    }
    if (k.mss > 1460) k.mss = 1460;
    k.peer_win = (u16)((t[14] << 8) | t[15]);
    k.state = SYN_RCVD;
    k.born = k.progress = ticks;
    k.rto = 500;
    segment(k, F_SYN | F_ACK, k.iss, 0, 0);
    tlog("tcp: SYN from %u.%u.%u.%u:%u to port %u\n", ip[12], ip[13], ip[14], ip[15], k.c.port, listen_port);
}

void process()
{
    while (rxq_n) {
        const u8* f = rxq + rxq_head * net::FRAME_MAX;
        unsigned len = rxq_len[rxq_head];
        const u8* t;
        unsigned tl;
        int i = ours(f, len, &t, &tl);
        if (i >= 0) {
            // IPv6: send to whoever brings the server's segments. A router
            // may forward our SYN to a server on the same link that then
            // answers us directly; a router that tracks connections then
            // drops the rest of ours (it never saw the SYN-ACK). The MAC
            // the answers come from reaches the server either way.
            Conn& k = conns[i];
            if (k.c.family == 6 && memcmp(k.c.hop_mac, f + 6, 6)) {
                tlog("tcp: the server's segments come from %02x:%02x:%02x:%02x:%02x:%02x: sending there\n",
                     f[6], f[7], f[8], f[9], f[10], f[11]);
                memcpy(k.c.hop_mac, f + 6, 6);
            }
            if (k.c.family == 6) k.peer_mac = true;
            segment_in(k, t, tl);
        }
        else if (listen_syn(f, len, &t, &tl)) passive_open(f, t, tl);
        else neighbors(f, len);
        rxq_head = (rxq_head + 1) % RXQ;
        rxq_n--;
    }
}

// Send what the window allows; again what wasn't acknowledged in time.
void output(Conn& k)
{
    if (k.state == SYN_RCVD) {
        if ((u32)(ticks - k.born) > 15000) { tlog("tcp: no ACK for our SYN-ACK: dropped\n"); k.state = DEAD; return; }
        if ((u32)(ticks - k.progress) >= k.rto) {
            segment(k, F_SYN | F_ACK, k.iss, 0, 0);
            k.progress = ticks;
            k.rto = k.rto * 2 > 4000 ? 4000 : k.rto * 2;
        }
        return;
    }
    if (k.state == SYN_SENT) {
        if (zero(k.c.hop_mac, 6)) {            // the next hop's MAC first
            const u8* hop = k.c.family == 4 ? k.c.hop4 : k.c.hop6;
            if (nb_find(k.c.family, hop, k.c.hop_mac)) {
                k.progress = ticks - k.rto;
                tlog("tcp: next hop's MAC %02x:%02x:%02x:%02x:%02x:%02x (cache)\n", k.c.hop_mac[0], k.c.hop_mac[1],
                     k.c.hop_mac[2], k.c.hop_mac[3], k.c.hop_mac[4], k.c.hop_mac[5]);
                return;
            }
            if ((u32)(ticks - k.progress) >= 300) { ask_hop(k.c); k.progress = ticks; }
            return;
        }
        if ((u32)(ticks - k.progress) >= k.rto) {
            ask_hop(k.c);
            segment(k, F_SYN, k.iss, 0, 0);
            k.progress = ticks;
            k.rto = k.rto * 2 > 4000 ? 4000 : k.rto * 2;
        }
        return;
    }
    if (k.state != OPEN) return;
    if (k.snd_una != k.snd_nxt && (u32)(ticks - k.progress) >= k.rto) {
        tlog("tcp: nothing acknowledged in %u ms: again from %u\n", k.rto, k.snd_una - k.iss);
        k.snd_nxt = k.snd_una;
        k.progress = ticks;
        k.rto = k.rto * 2 > 4000 ? 4000 : k.rto * 2;
        if (k.rto >= 2000) ask_hop(k.c);
    }
    u32 end = k.tx_base + k.tx_len;
    for (int burst = 0; burst < 48 && sdiff(end, k.snd_nxt) > 0; burst++) {
        u32 inflight = k.snd_nxt - k.snd_una, win = k.peer_win;
        if (!win && !inflight && (u32)(ticks - k.progress) >= k.rto) win = 1;   // a window probe
        if (inflight >= win) break;
        u32 n = end - k.snd_nxt;
        if (n > k.mss) n = k.mss;
        if (n > win - inflight) n = win - inflight;
        if (inflight == 0) k.progress = ticks;
        segment(k, F_ACK | F_PSH, k.snd_nxt, k.tx + (k.snd_nxt - k.tx_base), n);
        k.snd_nxt += n;
    }
    if (k.need_ack) segment(k, F_ACK, k.snd_nxt, 0, 0);
}

} // namespace

// net.cpp: a frame from the wire. True: it was ours (not for DOS).
bool tcp9p_rx(const u8* f, unsigned len)
{
    const u8* t;
    unsigned tl;
    if (uw.on && !uw.done && len >= 14 + 28) {                 // sock_api's UDP answer?
        u16 ty = (u16)((f[12] << 8) | f[13]);
        const u8 *ip = f + 14, *u = 0, *src = 0;
        unsigned ul = 0;
        if (ty == 0x0800 && uw.fam == 4 && (ip[0] >> 4) == 4 && ip[9] == 17) {
            unsigned ihl = (ip[0] & 15) * 4u;
            src = ip + 12; u = ip + ihl; ul = len - 14 - ihl;
        } else if (ty == 0x86DD && uw.fam == 6 && ip[6] == 17 && len >= 14 + 48) {
            src = ip + 8; u = ip + 40; ul = len - 54;
        }
        if (u && ul >= 8 && !memcmp(src, uw.src, uw.fam == 4 ? 4 : 16) &&
            (u16)((u[0] << 8) | u[1]) == uw.sport && (u16)((u[2] << 8) | u[3]) == uw.dport) {
            unsigned n = (unsigned)((u[4] << 8) | u[5]);
            n = n < 8 ? 0 : n - 8;
            if (n > ul - 8) n = ul - 8;
            if (n > uw.room) n = uw.room;
            memcpy(uw.buf, u + 8, n);
            uw.len = n;
            uw.done = true;
            return true;
        }
    }
    bool mine = ours(f, len, &t, &tl) >= 0 || listen_syn(f, len, &t, &tl);
    u16 ty = (u16)((f[12] << 8) | f[13]);
    if (!mine && ty != 0x0806 && !(ty == 0x86DD && len > 54 && f[20] == 58)) return false;
    if (rxq_n == RXQ) { dropped++; return mine; }
    int i = (rxq_head + rxq_n) % RXQ;
    memcpy(rxq + i * net::FRAME_MAX, f, len);
    rxq_len[i] = (u16)len;
    rxq_n++;
    return mine;                               // ARP and ND: DOS sees them too
}
bool tcp9p_active() { return nactive > 0; }
void tcp9p_tick()                              // net.cpp, the timer: neighbors, late segments
{
    if (!nactive) return;
    process();
    // A DOS program's connection it no longer asks about (it ended without
    // closing it: a crash, Ctrl-C): closed after a minute. A program that
    // runs polls many times a second, even at a prompt.
    for (int i = 0; i < NCONN; i++)
        if (conns[i].api && conns[i].state != CLOSED && (u32)(ticks - conns[i].api_seen) > 60000) {
            tlog("tcp: connection %d left behind by a DOS program: closed\n", i);
            conns[i].api = false;
            tcp9p_close(i);
        }
    for (auto& l : listeners)                  // likewise a port it listened on
        if (l.port && l.api && (u32)(ticks - l.api_seen) > 60000) {
            tlog("tcp: port %u left listening by a DOS program: closed\n", l.port);
            listen_drop(l);
        }
    if (!nactive) return;
    for (auto& k : conns) if (k.state == OPEN && k.need_ack) segment(k, F_ACK, k.snd_nxt, 0, 0);
    for (auto& k : conns) if (k.state == SYN_RCVD) output(k);
    for (int i = 0; i < NCONN; i++)            // a passive one that never opened: freed
        if (conns[i].passive && conns[i].state == DEAD && !conns[i].accept_pending && conns[i].born && (u32)(ticks - conns[i].born) > 15000 && !conns[i].api) {
            conns[i].born = 0;
            tcp9p_close(i);
        }
}

namespace {
// A free connection, its buffers and ISS ready (state still CLOSED, counted active): its number, or -1.
int conn_alloc()
{
    if (!rxq) rxq = (u8*)phys_try_alloc(RXQ * net::FRAME_MAX);
    if (!rxq) return -1;
    int i = 0;
    while (i < NCONN && conns[i].state != CLOSED) i++;
    if (i == NCONN) return -1;
    Conn& k = conns[i];
    u8 *tx = k.tx, *rx = k.rx;
    memset(&k, 0, sizeof k);
    k.tx = tx ? tx : (u8*)phys_try_alloc(TXBUF);
    k.rx = rx ? rx : (u8*)phys_try_alloc(RXBUF);
    if (!k.tx || !k.rx) return -1;
    k.iss = (u32)tsc_read() ^ (u32)(tsc_read() >> 17) ^ ticks * 2654435761u;
    k.state = DEAD;                            // taken; the caller sets the real state
    nactive++;
    net_keep_rx(true);
    return i;
}
}

// A connection to cfg started (SYN_SENT): its number, or -1 no memory
static int tcp9p_start(const Tcp9pCfg& cfg)
{
    int i = conn_alloc();
    if (i < 0) return -1;
    Conn& k = conns[i];
    k.c = cfg;
    k.state = SYN_SENT;
    k.rto = 500;
    k.progress = ticks - k.rto;                // the SYN now
    return i;
}

namespace {
// Listen on port: 0 done, 1 taken (by the other kind, or every slot used), 2 no memory
int listen_add(u16 port, bool api, const u8* my4)
{
    if (!rxq) rxq = (u8*)phys_try_alloc(RXQ * net::FRAME_MAX);
    if (!rxq) return 2;
    if (!port) return 1;
    if (Listener* l = listener_of(port)) {
        if (l->api != api) return 1;
        if (my4) memcpy(l->my4, my4, 4);
        l->api_seen = ticks;
        return 0;
    }
    for (auto& l : listeners)
        if (!l.port) {
            l.port = port; l.api = api; l.api_seen = ticks;
            if (my4) memcpy(l.my4, my4, 4); else memset(l.my4, 0, 4);
            if (!nlisten++) { nactive++; net_keep_rx(true); }   // frames to tcp9p_rx from now on
            return 0;
        }
    return 1;
}

void listen_drop(Listener& l)
{
    for (int i = 0; i < NCONN; i++)            // connections nobody took: gone
        if (conns[i].passive && conns[i].c.local_port == l.port && !conns[i].api &&
            (conns[i].accept_pending || conns[i].state == SYN_RCVD)) {
            conns[i].accept_pending = false;
            tcp9p_close(i);
        }
    l.port = 0;
    if (!--nlisten && !--nactive) net_keep_rx(false);
}
}

// Listen on port (IPv4, DOS's address): new connections come from tcp9p_accept.
void tcp9p_listen(u16 port) { listen_add(port, false, 0); }

// A connection opened by a SYN to port, once: its number, or -1.
int tcp9p_accept(u16 port)
{
    for (int i = 0; i < NCONN; i++)
        if (conns[i].accept_pending && conns[i].c.local_port == port) { conns[i].accept_pending = false; return i; }
    return -1;
}

// What tcp9p_pump does without polling the card (the timer's net_tick has):
// take what came, send what can go. False: the connection is gone.
bool tcp9p_service(int i)
{
    process();
    output(conns[i]);
    return conns[i].state == OPEN;
}

// Bytes queued but not yet acknowledged.
u32 tcp9p_unacked(int i) { const Conn& k = conns[i]; return k.state == OPEN ? k.tx_base + k.tx_len - k.snd_una : 0; }

// Close with a FIN (what was sent is through): the peer sees the end, not a reset.
void tcp9p_close_fin(int i)
{
    if (i < 0 || i >= NCONN || conns[i].state == CLOSED) return;
    Conn& k = conns[i];
    if (k.state == OPEN) segment(k, F_FIN | F_ACK, k.snd_nxt, 0, 0);
    k.state = CLOSED;
    if (!--nactive) net_keep_rx(false);
}

// Its peer's IPv4 address (a passive connection's caller).
void tcp9p_peer(int i, u8* ip4) { memcpy(ip4, conns[i].c.server, 4); }

// A connection to cfg: its number, or -1 no memory, -2 no answer, -3 refused
int tcp9p_open(const Tcp9pCfg& cfg)
{
    int i = tcp9p_start(cfg);
    if (i < 0) return i;
    Conn& k = conns[i];
    u32 start = ticks;
    while (k.state == SYN_SENT && (u32)(ticks - start) < 8000) tcp9p_pump(i);
    if (k.state == OPEN) return i;
    int e = k.state == DEAD ? -3 : -2;
    tcp9p_close(i);
    return e;
}

void tcp9p_close(int i)
{
    if (i < 0 || i >= NCONN || conns[i].state == CLOSED) return;
    Conn& k = conns[i];
    if (k.state == OPEN) segment(k, F_RST | F_ACK, k.snd_nxt, 0, 0);
    k.state = CLOSED;
    if (!--nactive) net_keep_rx(false);
}

// Queue bytes to send: false when the buffer is full or the connection gone.
bool tcp9p_send(int i, const u8* p, u32 n)
{
    Conn& k = conns[i];
    if (k.state != OPEN) return false;
    if (k.tx_len + n > TXBUF) {                // drop what's acknowledged
        u32 acked = k.snd_una - k.tx_base;
        memmove(k.tx, k.tx + acked, k.tx_len - acked);
        k.tx_base += acked; k.tx_len -= acked;
        if (k.tx_len + n > TXBUF) return false;
    }
    memcpy(k.tx + k.tx_len, p, n);
    k.tx_len += n;
    return true;
}

// Poll the card, take what came, send what can go. False: the connection is gone.
bool tcp9p_pump(int i)
{
    net_poll();
    process();
    output(conns[i]);
    tick_poll();
    return conns[i].state == OPEN || conns[i].state == SYN_SENT;
}

u8* tcp9p_data(int i, u32* have) { *have = conns[i].rx_len; return conns[i].rx; }
void tcp9p_consume(int i, u32 n)
{
    Conn& k = conns[i];
    if (n > k.rx_len) n = k.rx_len;
    u32 before = RXBUF - k.rx_len;
    memmove(k.rx, k.rx + n, k.rx_len - n);
    k.rx_len -= n;
    if (before < 8192 && RXBUF - k.rx_len >= 8192 && k.state == OPEN) segment(k, F_ACK, k.snd_nxt, 0, 0);   // the window opens again
}

// ---- for DOS programs: INT 2Fh AX=564Eh BL=13-18 (sock_api) ----

namespace {

// One UDP question to c.server:c.port from c.local_port, and its answer
// (DNS): the answer's length, -1 none in time, -2 the next hop unknown.
int udp_ask(Tcp9pCfg c, const u8* q, unsigned qn, u8* ans, unsigned room, u32 ms)
{
    static u8 f[net::FRAME_MAX];
    if (!rxq) rxq = (u8*)phys_try_alloc(RXQ * net::FRAME_MAX);
    if (!rxq || qn > 1400) return -1;
    nactive++;                                 // frames to tcp9p_rx meanwhile
    net_keep_rx(true);
    udp_cfg = &c;
    int fam = c.family, ret = -1;
    const u8* hop = fam == 4 ? c.hop4 : c.hop6;
    u32 start = ticks, asked = 0;
    bool first = true;
    // Ask for the next hop every time, even when we know its MAC: that tells
    // it ours, so its answer needn't wait on an ARP or ND that nothing answered
    // while no connection was open (its cache of us runs out after minutes).
    ask_hop(c);
    while (zero(c.hop_mac, 6) && !nb_find(fam, hop, c.hop_mac) && (u32)(ticks - start) < 1500) {
        if (first || (u32)(ticks - asked) >= 300) { ask_hop(c); asked = ticks; first = false; }
        net_poll(); process(); tick_poll();
    }
    if (zero(c.hop_mac, 6)) { tlog("udp: the next hop didn't answer\n"); ret = -2; goto out; }
    tlog("udp: asking (%u bytes, %u ms)\n", qn, ms);
    {
        uw = UdpWait();
        uw.fam = fam;
        memcpy(uw.src, c.server, 16);
        uw.sport = c.port; uw.dport = c.local_port;
        uw.buf = ans; uw.room = room;
        uw.on = true;
        memcpy(f, c.hop_mac, 6);
        memcpy(f + 6, net_cur_mac(), 6);
        u8 *ip = f + 14, *u;
        u32 ps;
        unsigned ul = 8 + qn;
        if (fam == 4) {
            f[12] = 0x08; f[13] = 0x00;
            unsigned tot = 20 + ul;
            ip[0] = 0x45; ip[1] = 0; ip[2] = (u8)(tot >> 8); ip[3] = (u8)tot;
            ip[4] = (u8)(ticks >> 8); ip[5] = (u8)ticks; ip[6] = 0x40; ip[7] = 0;
            ip[8] = 64; ip[9] = 17; ip[10] = ip[11] = 0;
            memcpy(ip + 12, c.my4, 4); memcpy(ip + 16, c.server, 4);
            u16 s = ~csum_add(0, ip, 20);
            ip[10] = (u8)(s >> 8); ip[11] = (u8)s;
            u = ip + 20;
            ps = csum_add(0, ip + 12, 8) + 17 + ul;
        } else {
            f[12] = 0x86; f[13] = 0xDD;
            ip[0] = 0x60; ip[1] = ip[2] = ip[3] = 0;
            ip[4] = (u8)(ul >> 8); ip[5] = (u8)ul; ip[6] = 17; ip[7] = 64;
            bool ll = c.server[0] == 0xFE && (c.server[1] & 0xC0) == 0x80;
            memcpy(ip + 8, ll || zero(c.my6, 16) ? c.my6ll : c.my6, 16);
            memcpy(ip + 24, c.server, 16);
            u = ip + 40;
            ps = csum_add(0, ip + 8, 32) + 17 + ul;
        }
        u[0] = (u8)(c.local_port >> 8); u[1] = (u8)c.local_port;
        u[2] = (u8)(c.port >> 8); u[3] = (u8)c.port;
        u[4] = (u8)(ul >> 8); u[5] = (u8)ul; u[6] = u[7] = 0;
        memcpy(u + 8, q, qn);
        u16 s = ~csum_add(ps, u, ul);
        if (!s) s = 0xFFFF;
        u[6] = (u8)(s >> 8); u[7] = (u8)s;
        unsigned flen = (unsigned)(u - f) + ul;
        start = ticks;
        u32 sent = 0;
        for (int tries = 0; !uw.done && (u32)(ticks - start) < ms; ) {
            if (!tries || ((u32)(ticks - sent) >= ms / 2 && tries < 2)) {
                send_frame(f, flen);
                sent = ticks; tries++;
            }
            net_poll(); process(); tick_poll();
        }
        if (uw.done) ret = (int)uw.len;
        uw.on = false;
        tlog("udp: %s\n", uw.done ? "answered" : "no answer");
    }
out:
    udp_cfg = 0;
    if (!--nactive) net_keep_rx(false);
    return ret;
}

int api_state(const Conn& k)                   // 0 connecting, 1 open, 2 closed (FIN), 3 reset/refused, 4 none
{
    if (!k.api || k.state == CLOSED) return 4;
    if (k.state == SYN_SENT) return 0;
    if (k.state == OPEN) return 1;
    return k.reset ? 3 : 2;
}

void api_pump(Conn& k)
{
    net_poll();
    process();
    if (k.state == SYN_SENT || k.state == OPEN) output(k);
    tick_poll();
}

u16 local_port_pick()
{
    static u16 next;
    if (!next) next = (u16)(49152 + ((u32)tsc_read() % 8192));
    if (++next < 49152) next = 49152;
    return next;
}

} // namespace

// INT 2Fh AX=564Eh, from net_api:
//  13  TCP connect: ES:DI -> Tcp9pCfg (local_port 0: vmdos picks; hop_mac
//      zero: vmdos asks hop4/hop6 for it): AX = handle, FFFFh none free.
//      It runs in the background: BL=17 tells when it's open.
//  14  close handle DX (FFFFh: every one a DOS program opened)
//  15  send DS:SI, CX bytes on DX: AX = bytes taken (0: no room now),
//      FFFFh not open
//  16  receive into ES:DI, CX room, from DX: CX = bytes, AX = state
//  17  status of DX: AX = state (0 connecting, 1 open, 2 closed by the
//      server, 3 reset or refused, 4 no such), CX = bytes waiting (at most
//      FFFFh), DX = bytes not yet acknowledged (at most FFFFh)
//  18  one UDP question and answer (DNS): ES:DI -> SockUdp: AX = 0 and
//      CX = the answer's length (in data), 1 no answer in time, 2 the next
//      hop didn't answer
//  19  listen on TCP port CX (IPv4), at the address ES:DI (4 bytes; 0.0.0.0:
//      DOS's, as vmdos saw DHCP give it): AX = 0, 1 the port is the remote
//      prompt's or no slot is free, 2 no memory. Ask again (or BL=20) at
//      least once a minute, or it's closed as left behind.
//  20  accept on port CX: AX = a handle for BL=14-17 (open), FFFFh none yet;
//      the caller's IPv4 address into ES:DI (4 bytes), its port in DX
//  21  stop listening on port CX (FFFFh: every one a DOS program listens on);
//      connections not yet accepted are closed
struct __attribute__((packed)) SockUdp {
    Tcp9pCfg c;
    u16 len, timeout_ms;
    u8 data[1400];
};

static void sock_call(struct regs* r, int fn);

void sock_api(struct regs* r, int fn)
{
    tick_poll_begin();                         // time goes on while we wait (interrupts are off here)
    sock_call(r, fn);
    tick_poll_end();
}

static void sock_call(struct regs* r, int fn)
{
    if (fn == 18) {
        SockUdp* q = (SockUdp*)gptr(LIN(r->v86_es, DI(r)));
        if (!q->c.local_port) q->c.local_port = local_port_pick();
        u32 ms = q->timeout_ms ? q->timeout_ms : 2000;
        int n = udp_ask(q->c, q->data, q->len > 1400 ? 1400 : q->len, q->data, 1400, ms);
        if (n >= 0) { AX(r) = 0; CX(r) = (u16)n; }
        else { AX(r) = n == -2 ? 2 : 1; CX(r) = 0; }
        return;
    }
    if (fn == 13) {
        Tcp9pCfg c;
        memcpy(&c, gptr(LIN(r->v86_es, DI(r))), sizeof c);
        if (!c.local_port) c.local_port = local_port_pick();
        int i = tcp9p_start(c);
        if (i < 0) { AX(r) = 0xFFFF; return; }
        conns[i].api = true;
        conns[i].api_seen = ticks;
        api_pump(conns[i]);
        AX(r) = (u16)i;
        return;
    }
    if (fn == 19) {
        AX(r) = (u16)listen_add(CX(r), true, gptr(LIN(r->v86_es, DI(r))));
        return;
    }
    if (fn == 20) {
        Listener* l = listener_of(CX(r));
        AX(r) = 0xFFFF;
        if (!l || !l->api) return;
        l->api_seen = ticks;
        net_poll(); process(); tick_poll();
        int i = tcp9p_accept(CX(r));
        if (i < 0) return;
        conns[i].api = true;
        conns[i].api_seen = ticks;
        memcpy(gptr(LIN(r->v86_es, DI(r))), conns[i].c.server, 4);   // the caller
        DX(r) = conns[i].c.port;
        AX(r) = (u16)i;
        return;
    }
    if (fn == 21) {
        for (auto& l : listeners)
            if (l.port && l.api && (CX(r) == 0xFFFF || l.port == CX(r))) listen_drop(l);
        AX(r) = 0;
        return;
    }
    unsigned h = DX(r);
    if (fn == 14 && h == 0xFFFF) {
        for (int i = 0; i < NCONN; i++) if (conns[i].api) { conns[i].api = false; tcp9p_close(i); }
        for (auto& l : listeners) if (l.port && l.api) listen_drop(l);
        AX(r) = 0;
        return;
    }
    if (h >= (unsigned)NCONN || !conns[h].api) { AX(r) = 0xFFFF; CX(r) = 0; return; }
    Conn& k = conns[h];
    k.api_seen = ticks;
    switch (fn) {
    case 14:
        k.api = false;
        tcp9p_close((int)h);
        AX(r) = 0;
        return;
    case 15: {
        api_pump(k);
        if (k.state != OPEN) { AX(r) = 0xFFFF; return; }
        u32 n = CX(r), acked = k.snd_una - k.tx_base;
        if (k.tx_len + n > TXBUF && acked) {   // make room: drop what's acknowledged
            memmove(k.tx, k.tx + acked, k.tx_len - acked);
            k.tx_base += acked; k.tx_len -= acked;
        }
        if (k.tx_len + n > TXBUF) n = TXBUF - k.tx_len;
        if (n) {
            memcpy(k.tx + k.tx_len, gptr(LIN(r->v86_ds, SI(r))), n);
            k.tx_len += n;
            output(k);
        }
        AX(r) = (u16)n;
        return; }
    case 16: {
        api_pump(k);
        u32 n = CX(r) < k.rx_len ? CX(r) : k.rx_len;
        if (n) {
            memcpy(gptr(LIN(r->v86_es, DI(r))), k.rx, n);
            tcp9p_consume((int)h, n);
        }
        CX(r) = (u16)n;
        AX(r) = (u16)api_state(k);
        return; }
    case 17: {
        api_pump(k);
        AX(r) = (u16)api_state(k);
        CX(r) = (u16)(k.rx_len > 0xFFFF ? 0xFFFF : k.rx_len);
        u32 unacked = k.state == OPEN ? k.tx_base + k.tx_len - k.snd_una : 0;
        DX(r) = (u16)(unacked > 0xFFFF ? 0xFFFF : unacked);
        return; }
    }
    AX(r) = 0xFFFF;
}
