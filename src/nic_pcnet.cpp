// AMD PCnet-PCI: VirtualBox's PCnet-PCI II and PCnet-FAST III (what it gives
// a DOS machine), VMware's "vlance", QEMU's -nic model=pcnet, and real
// Am79C970A to Am79C976 cards. Linux: drivers/net/ethernet/amd/pcnet32.c.
//
// Registers through the I/O BAR: an address port, then the CSR or BCR data
// port, in 16-bit or 32-bit form (whichever the card is left in after its
// reset). Software style 2: 32-bit descriptors of 16 bytes in two rings,
// polled. The address filter is only taken while the chip is stopped, so a
// change of mode or address starts it again from its initialization block.
//
// "pcnet=off" leaves them to a module (the WIFISIM test ones).
#include "net.hpp"

using namespace net;

namespace {
namespace pn {

enum { RDP = 0x10, W_RAP = 0x12, W_RESET = 0x14, W_BDP = 0x16, D_RAP = 0x14, D_RESET = 0x18, D_BDP = 0x1C };
enum { INIT = 0x0001, STRT = 0x0002, STOP = 0x0004, TDMD = 0x0008, IDON = 0x0100, MISS = 0x1000, ACK = 0x7F00 };   // CSR0
enum { DRX = 0x0001, DRCVBC = 0x4000, PROM = 0x8000 };         // the init block's mode (CSR15)
const uint32_t OWN = 0x80000000u, ERR = 0x40000000u, STP = 0x02000000u, ENP = 0x01000000u, ONES = 0xF000;
const int NRX = 32, NTX = 16, BUF = 1536;       // rings: powers of 2

struct Desc { uint32_t addr, ctl, len, res; };
struct InitBlock { uint32_t mode; uint8_t mac[6]; uint16_t res; uint32_t filter[2], rx, tx; };
static_assert(sizeof(InitBlock) == 28, "PCnet init block");

volatile Desc* rxd(Card& c) { return (volatile Desc*)c.rxd; }
volatile Desc* txd(Card& c) { return (volatile Desc*)c.txd; }

uint16_t csr(Card& c, int i)
{
    if (c.pn.dw) { outl(c.io + D_RAP, i); return (uint16_t)inl(c.io + RDP); }
    outw(c.io + W_RAP, (uint16_t)i); return inw(c.io + RDP);
}
void csr_w(Card& c, int i, uint16_t v)
{
    if (c.pn.dw) { outl(c.io + D_RAP, i); outl(c.io + RDP, v); }
    else { outw(c.io + W_RAP, (uint16_t)i); outw(c.io + RDP, v); }
}
uint16_t bcr(Card& c, int i)
{
    if (c.pn.dw) { outl(c.io + D_RAP, i); return (uint16_t)inl(c.io + D_BDP); }
    outw(c.io + W_RAP, (uint16_t)i); return inw(c.io + W_BDP);
}
void bcr_w(Card& c, int i, uint16_t v)
{
    if (c.pn.dw) { outl(c.io + D_RAP, i); outl(c.io + D_BDP, v); }
    else { outw(c.io + W_RAP, (uint16_t)i); outw(c.io + W_BDP, v); }
}

bool match(uint32_t id, uint32_t)
{
    return (id == 0x20001022 || id == 0x20011022) && !strstr(cmdline, "pcnet=off");
}

// The rings empty, the filter for c.pn.mode and c.pn.addr, and running.
bool start(Card& c)
{
    csr_w(c, 0, STOP);
    bcr_w(c, 20, 2);                            // software style 2: 32-bit structures
    for (int i = 0; i < NRX; i++) {
        rxd(c)[i].addr = (uint32_t)(uintptr_t)(c.rxb + i * BUF);
        rxd(c)[i].len = 0;
        BARRIER();
        rxd(c)[i].ctl = OWN | ONES | ((uint32_t)-BUF & 0xFFF);
    }
    for (int i = 0; i < NTX; i++) txd(c)[i].ctl = 0;
    c.rx_cur = c.tx_cur = 0;
    int m = c.pn.mode;
    InitBlock* b = (InitBlock*)c.pn.init;
    b->mode = (m <= 1 ? DRX : m >= 6 ? PROM : 0) | (m == 2 ? DRCVBC : 0) | 5u << 20 | 4u << 28;   // log2 of the rings' sizes
    memcpy(b->mac, c.pn.addr, 6);
    b->res = 0;
    b->filter[0] = b->filter[1] = m >= 4 ? 0xFFFFFFFF : 0;      // multicast
    b->rx = (uint32_t)(uintptr_t)c.rxd;
    b->tx = (uint32_t)(uintptr_t)c.txd;
    BARRIER();
    csr_w(c, 3, 0x5F00);                        // no interrupts: polled
    csr_w(c, 4, 0x0915);                        // short frames padded; its own interrupts off
    csr_w(c, 1, (uint16_t)(uintptr_t)b);
    csr_w(c, 2, (uint16_t)((uintptr_t)b >> 16));
    csr_w(c, 0, INIT);
    for (int i = 0; i < 1000 && !(csr(c, 0) & IDON); i++) udelay(10);
    if (!(csr(c, 0) & IDON)) return false;
    csr_w(c, 0, IDON | STRT);
    return true;
}

bool init(Card& c)
{
    uint32_t bar = pci_read(c.pci, 0x10);
    if (!(bar & 1)) return false;
    c.io = (uint16_t)(bar & 0xFFFC);
    pci_d0(c.pci);
    pci_write(c.pci, 0x04, (pci_read(c.pci, 0x04) & 0xFFFF) | 0x405u);   // I/O, bus master; INTx off
    // Reset in whichever form it is in; then see which that was (Linux's checks)
    inl(c.io + D_RESET);
    inw(c.io + W_RESET);
    udelay(100);
    c.pn.dw = false;
    outw(c.io + W_RAP, 88);
    bool word = inw(c.io + W_RAP) == 88 && csr(c, 0) == STOP;
    if (!word) {
        c.pn.dw = true;
        outl(c.io + D_RAP, 88);
        if ((inl(c.io + D_RAP) & 0xFFFF) != 88 || csr(c, 0) != STOP) return false;
    }
    uint32_t chip = ((uint32_t)csr(c, 88) | (uint32_t)csr(c, 89) << 16) >> 12 & 0xFFFF;
    for (int i = 0; i < 6; i++) c.mac[i] = inb(c.io + i);
    bcr_w(c, 2, bcr(c, 2) | 2);                 // the port picked by itself (10BASE-T or the other)
    if (!c.rxd) {
        c.rxd = (uint8_t*)phys_alloc(4096);     // both rings and the init block, in one page
        c.txd = c.rxd + 1024;
        c.pn.init = c.rxd + 2048;
        c.rxb = (uint8_t*)phys_alloc(NRX * BUF);
        c.txb = (uint8_t*)phys_alloc(NTX * BUF);
    }
    memcpy(c.pn.addr, c.mac, 6);
    c.pn.mode = 1;
    c.pn.chip = (uint16_t)chip;
    snprintf(c.name, sizeof c.name, chip == 0x2625 || chip == 0x2627 || chip == 0x2628 ? "PCnet-FAST III" :
             chip == 0x2623 || chip == 0x2624 ? "PCnet-FAST" : chip == 0x2621 ? "PCnet-PCI II" : "PCnet");
    return start(c);
}

bool link(Card& c) { return bcr(c, 4) != 0xC0; }        // the link LED's register: C0h, the LED off (as Linux)

uint8_t speed(Card& c) { return c.pn.chip == 0x2621 ? link_info(10, -1) : 0; }

void set_mode(Card& c, int m)
{
    if (m == c.pn.mode) return;
    c.pn.mode = m;
    if (!start(c)) kprintf("net: %s: didn't start again\n", c.name);
}

void set_mac(Card& c, const uint8_t* a)
{
    if (!memcmp(a, c.pn.addr, 6)) return;
    memcpy(c.pn.addr, a, 6);
    if (!start(c)) kprintf("net: %s: didn't start again\n", c.name);
}

void poll(Card& c)
{
    uint16_t s = csr(c, 0);
    if (s & ACK) csr_w(c, 0, s & ACK);
    if (s & MISS) st.rx_err++;
    for (int n = 0; n < NRX && room(); n++) {
        volatile Desc& d = rxd(c)[c.rx_cur];
        uint32_t ctl = d.ctl;
        if (ctl & OWN) break;
        BARRIER();
        unsigned len = d.len & 0xFFF;           // with its CRC
        if ((ctl & (ERR | STP | ENP)) != (STP | ENP) || len < 18 || len - 4 > 1514) st.rx_err++;
        else enqueue(c.rxb + c.rx_cur * BUF, len - 4);
        d.len = 0;
        BARRIER();
        d.ctl = OWN | ONES | ((uint32_t)-BUF & 0xFFF);
        c.rx_cur = (c.rx_cur + 1) % NRX;
    }
}

bool send(Card& c, const uint8_t* f, unsigned len)
{
    volatile Desc& d = txd(c)[c.tx_cur];
    for (int i = 0; i < 2000 && (d.ctl & OWN); i++) udelay(5);
    if (d.ctl & OWN) return false;
    uint8_t* b = c.txb + c.tx_cur * BUF;
    memcpy(b, f, len);
    if (len < 60) { memset(b + len, 0, 60 - len); len = 60; }
    d.addr = (uint32_t)(uintptr_t)b;
    d.len = 0;
    BARRIER();
    d.ctl = OWN | STP | ENP | ONES | ((uint32_t)-(int)len & 0xFFF);
    c.tx_cur = (c.tx_cur + 1) % NTX;
    csr_w(c, 0, TDMD);
    return true;
}
} // namespace pn
} // namespace

const NicDriver net::nic_pcnet = {
    KIND_PCNET, pn::match,
    pn::init, pn::link, pn::set_mode, pn::set_mac, pn::poll, pn::send, nullptr, pn::speed,
};
