/* The part of Linux that brcmsmac and bcma (third_party/brcmsmac, compiled
   unchanged) use, for a vmdos module: types, bits, lists, memory, PCI, DMA,
   timers, sk_buffs and mac80211's structures. modules/brcmsmac/linux.c has
   the functions. Every <linux/...> and <net/...> header the sources ask for
   (modules/brcmsmac/stub) is this one.

   Everything runs on one CPU from vmdos's tick or a DOS call, never one
   inside the other: locks are nothing, "atomic" is a plain int. The bus
   address of memory is its address. The machine is little-endian. */
#ifndef VMD_LINUX_H
#define VMD_LINUX_H

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

typedef uint8_t u8, __u8;   typedef uint16_t u16, __u16;
typedef uint32_t u32, __u32; typedef uint64_t u64, __u64;
typedef int8_t s8, __s8;    typedef int16_t s16, __s16;
typedef int32_t s32, __s32; typedef int64_t s64, __s64;
typedef u16 __le16, __be16; typedef u32 __le32, __be32; typedef u64 __le64;
typedef unsigned int uint; typedef unsigned long ulong; typedef unsigned short ushort;
typedef _Bool bool;
typedef int32_t ssize_t; typedef unsigned gfp_t; typedef u32 dma_addr_t; typedef u32 phys_addr_t;
typedef u32 resource_size_t;
#define true 1
#define false 0

#define __iomem
#define __force
#define __init
#define __exit
#define __rcu
#define __percpu
#define __must_check
#define __maybe_unused __attribute__((unused))
#define __always_unused __attribute__((unused))
#define __packed __attribute__((packed))
#define __aligned(n) __attribute__((aligned(n)))
#define __printf(a, b) __attribute__((format(printf, a, b)))
#define __must_hold(x)
#define __counted_by(x)
#define fallthrough __attribute__((fallthrough))
#define noinline __attribute__((noinline))
#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define READ_ONCE(x) (*(volatile __typeof__(x) *)&(x))
#define barrier() __asm__ __volatile__("" : : : "memory")
#define mb() barrier()
#define wmb() barrier()
#define rmb() barrier()
#define dma_wmb() barrier()
#define cpu_relax() __asm__ __volatile__("pause")
#define EXPORT_SYMBOL(x)
#define EXPORT_SYMBOL_GPL(x)
#define MODULE_AUTHOR(x)
#define MODULE_DESCRIPTION(x)
#define MODULE_LICENSE(x)
#define MODULE_FIRMWARE(x)
#define MODULE_DEVICE_TABLE(a, b)
#define THIS_MODULE NULL
#define KBUILD_MODNAME "brcmsmac"
#define __stringify_1(x) #x
#define __stringify(x) __stringify_1(x)
#define IS_ENABLED(x) 0
#define IS_BUILTIN(x) 0

struct module;
struct dentry;

#define EPERM 1
#define ENOENT 2
#define EIO 5
#define ENXIO 6
#define EAGAIN 11
#define ENOMEM 12
#define EFAULT 14
#define EBUSY 16
#define EEXIST 17
#define ENODEV 19
#define EINVAL 22
#define ERANGE 34
#define EILSEQ 84
#define EBADF 77
#define EOPNOTSUPP 95
#define ENOTSUPP 524
#define ENOMSG 42
#define EIDRM 43
#define ENODATA 61
#define ETIMEDOUT 110
#define ERFKILL 132
#define EBADE 52
#define ESPIPE 29
#define EPROTO 71
#define ENOSPC 28
#define ENOSR 63
#define ENOBUFS 105
#define ENOMEDIUM 123
#define MAX_ERRNO 4095
#define PAGE_SIZE 4096

/* ---- numbers and bits */
#define BIT(n) (1UL << (n))
#define GENMASK(h, l) (((~0UL) << (l)) & (~0UL >> (31 - (h))))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a < _b ? _a : _b; })
#define max(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a > _b ? _a : _b; })
#define min_t(t, a, b) ({ t _a = (a); t _b = (b); _a < _b ? _a : _b; })
#define max_t(t, a, b) ({ t _a = (a); t _b = (b); _a > _b ? _a : _b; })
#define clamp(v, l, h) min(max(v, l), h)
#define abs(x) ({ __typeof__(x) _x = (x); _x < 0 ? -_x : _x; })
#define DIV_ROUND_CLOSEST(x, d) ({ __typeof__(x) _x = (x); __typeof__(d) _d = (d); \
	(((__typeof__(x))-1) > 0 || ((__typeof__(d))-1) > 0 || ((_x > 0) == (_d > 0))) ? ((_x + (_d / 2)) / _d) : ((_x - (_d / 2)) / _d); })
#define IS_ALIGNED(x, a) (((x) & ((__typeof__(x))(a) - 1)) == 0)
#define DIV_ROUND_UP(a, b) (((a) + (b) - 1) / (b))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((__typeof__(x))(a) - 1))
#define swap(a, b) do { __typeof__(a) _t = (a); (a) = (b); (b) = _t; } while (0)
#define container_of(p, type, m) ((type *)((char *)(p) - offsetof(type, m)))
#define container_of_const(p, type, m) container_of(p, type, m)
#define USHRT_MAX 0xffff
#define lower_32_bits(n) ((u32)(n))
#define upper_32_bits(n) ((u32)((u64)(n) >> 32))
static inline unsigned hweight8(unsigned v) { return __builtin_popcount(v & 0xff); }
static inline int fls(unsigned v) { return v ? 32 - __builtin_clz(v) : 0; }
static inline int ffs(int v) { return __builtin_ffs(v); }
static inline unsigned long int_sqrt(unsigned long x)
{
	unsigned long b, m, y = 0;
	if (x <= 1)
		return x;
	m = 1UL << ((fls(x) - 1) & ~1);
	while (m) {
		b = y + m;
		y >>= 1;
		if (x >= b) {
			x -= b;
			y += m;
		}
		m >>= 2;
	}
	return y;
}
#define cpu_to_le16(x) ((u16)(x))
#define cpu_to_le32(x) ((u32)(x))
#define le16_to_cpu(x) ((u16)(x))
#define le32_to_cpu(x) ((u32)(x))
#define cpu_to_be16(x) __builtin_bswap16(x)
#define cpu_to_be32(x) __builtin_bswap32(x)
#define be16_to_cpu(x) __builtin_bswap16(x)
#define le16_to_cpus(p) do {} while (0)
static inline void le16_to_cpu_array(__le16 *p, unsigned n) { (void)p; (void)n; }

#define BUILD_BUG_ON(c) _Static_assert(!(c), #c)
void lx_warn(const char *file, int line);
#define WARN_ON(c) ({ int _c = !!(c); if (_c) lx_warn(__FILE_NAME__, __LINE__); _c; })
#define WARN_ON_ONCE(c) ({ static bool _o; int _c = !!(c); if (_c && !_o) { _o = true; lx_warn(__FILE_NAME__, __LINE__); } _c; })
#define WARN(c, ...) WARN_ON(c)
#define WARN_ONCE(c, ...) WARN_ON_ONCE(c)
#define BUG_ON(c) WARN_ON(c)

/* ---- strings and printing (vmdlib's; log lines in linux.c) */
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strncpy(char *d, const char *s, size_t n);
int snprintf(char *buf, size_t n, const char *fmt, ...) __printf(3, 4);
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
#define sprintf(b, ...) snprintf(b, sizeof(b), __VA_ARGS__)
#define strscpy(d, s, ...) lx_strscpy(d, s, sizeof(d))
static inline ssize_t lx_strscpy(char *d, const char *s, size_t n)
{
	size_t l = strlen(s);
	size_t k = l < n ? l : n - 1;
	memcpy(d, s, k);
	d[k] = 0;
	return l < n ? (ssize_t)l : -7;
}
static inline const char *str_true_false(bool v) { return v ? "true" : "false"; }

struct va_format { const char *fmt; va_list *va; };
void lx_log(const char *fmt, ...);			/* the kernel log, "brcmsmac: " first */
void lx_vlog(const char *fmt, va_list ap);
static inline __printf(1, 2) void lx_nolog(const char *fmt, ...) { (void)fmt; }
#ifndef pr_fmt
#define pr_fmt(f) f
#endif
#define KERN_ERR ""
#define KERN_DEBUG ""
#define printk(...) lx_log(__VA_ARGS__)
#define printk_once(...) ({ static bool _o; if (!_o) { _o = true; lx_log(__VA_ARGS__); } })
#define no_printk(...) lx_nolog(__VA_ARGS__)
#define pr_err(...) lx_log(__VA_ARGS__)
#define pr_debug(...) lx_nolog(__VA_ARGS__)
#define dev_err(d, ...) lx_log(__VA_ARGS__)
#define dev_warn(d, ...) lx_log(__VA_ARGS__)
#define dev_info(d, ...) lx_log(__VA_ARGS__)
#define dev_dbg(d, ...) lx_nolog(__VA_ARGS__)
#define wiphy_err(w, ...) lx_log(__VA_ARGS__)
#define print_hex_dump_bytes(...) do {} while (0)
#define DUMP_PREFIX_OFFSET 0

/* ---- memory */
#define GFP_KERNEL 0
#define GFP_ATOMIC 0
void *lx_kzalloc(size_t n);
void lx_kfree(const void *p);
#define kmalloc(n, f) lx_kzalloc(n)
#define kzalloc(n, f) lx_kzalloc(n)
#define kcalloc(n, m, f) lx_kzalloc((size_t)(n) * (m))
#define kzalloc_obj(o, ...) ((__typeof__(o) *)lx_kzalloc(sizeof(o)))
#define kmalloc_obj(o, ...) ((__typeof__(o) *)lx_kzalloc(sizeof(o)))
#define kzalloc_objs(o, n, ...) ((__typeof__(o) *)lx_kzalloc(sizeof(o) * (n)))
#define kmalloc_objs(o, n, ...) ((__typeof__(o) *)lx_kzalloc(sizeof(o) * (n)))
#define kfree(p) lx_kfree(p)
#define kvfree(p) lx_kfree(p)
void *lx_memdup(const void *p, size_t n);
#define kvmemdup(p, n, f) lx_memdup(p, n)
#define kmemdup(p, n, f) lx_memdup(p, n)

/* ---- time: jiffies are milliseconds. They stand still while the driver
   runs (vmdos's tick is what runs it), so the time spent in udelay()
   counts as well: Linux's loops that wait "until jiffies says" end. */
#define HZ 1000
unsigned long lx_jiffies(void);
#define jiffies lx_jiffies()
#define msecs_to_jiffies(m) ((unsigned long)(m))
#define jiffies_to_msecs(j) ((unsigned)(j))
#define time_after(a, b) ((long)((b) - (a)) < 0)
#define time_after_eq(a, b) ((long)((a) - (b)) >= 0)
void lx_udelay(unsigned long us);
#define udelay(n) lx_udelay(n)
#define mdelay(n) lx_udelay((n) * 1000UL)
#define msleep(n) lx_udelay((n) * 1000UL)
#define usleep_range(a, b) lx_udelay(a)

/* ---- lists */
struct list_head { struct list_head *next, *prev; };
#define LIST_HEAD(n) struct list_head n = { &(n), &(n) }
static inline void INIT_LIST_HEAD(struct list_head *l) { l->next = l->prev = l; }
static inline void list_add_tail(struct list_head *n, struct list_head *h)
{
	n->prev = h->prev; n->next = h; h->prev->next = n; h->prev = n;
}
static inline void list_del(struct list_head *n) { n->next->prev = n->prev; n->prev->next = n->next; n->next = n->prev = NULL; }
static inline int list_empty(const struct list_head *h) { return h->next == h; }
#define list_entry(p, t, m) container_of(p, t, m)
#define list_for_each_entry(p, h, m) \
	for (p = list_entry((h)->next, __typeof__(*p), m); &p->m != (h); p = list_entry(p->m.next, __typeof__(*p), m))
#define list_for_each_entry_reverse(p, h, m) \
	for (p = list_entry((h)->prev, __typeof__(*p), m); &p->m != (h); p = list_entry(p->m.prev, __typeof__(*p), m))
#define list_for_each_entry_safe(p, n, h, m) \
	for (p = list_entry((h)->next, __typeof__(*p), m), n = list_entry(p->m.next, __typeof__(*p), m); \
	     &p->m != (h); p = n, n = list_entry(n->m.next, __typeof__(*n), m))

/* ---- locks: none needed (above) */
typedef struct { int x; } spinlock_t;
struct mutex { int x; };
#define spin_lock_init(l) ((void)(l))
#define spin_lock(l) ((void)(l))
#define spin_unlock(l) ((void)(l))
#define spin_lock_bh(l) ((void)(l))
#define spin_unlock_bh(l) ((void)(l))
#define spin_lock_irqsave(l, f) ((void)(l), (f) = 0)
#define spin_unlock_irqrestore(l, f) ((void)(l), (void)(f))
#define lockdep_assert_held(l) ((void)(l))
#define mutex_init(l) ((void)(l))
#define mutex_lock(l) ((void)(l))
#define mutex_unlock(l) ((void)(l))
typedef struct { int v; } atomic_t;
#define atomic_set(a, n) ((a)->v = (n))
#define atomic_read(a) ((a)->v)
#define atomic_inc(a) ((a)->v++)
#define atomic_dec(a) ((a)->v--)
typedef struct { int x; } wait_queue_head_t;
#define init_waitqueue_head(w) ((void)(w))
#define wake_up(w) ((void)(w))
/* (busy, as nothing else would make the condition true meanwhile) */
#define wait_event_timeout(w, c, t) ({ long _t = (t); while (!(c) && _t > 0) { lx_udelay(1000); _t--; } _t; })
#define schedule() do {} while (0)

/* ---- deferred work: run by lx_poll() */
struct tasklet_struct { void (*fn)(struct tasklet_struct *t); bool set; };
#define tasklet_setup(t, f) ((t)->fn = (f), (t)->set = false)
void tasklet_schedule(struct tasklet_struct *t);
#define tasklet_kill(t) ((t)->set = false)
#define from_tasklet(v, t, f) container_of(t, __typeof__(*(v)), f)
struct work_struct { void (*fn)(struct work_struct *w); };
struct delayed_work { struct work_struct work; bool set; u32 due; struct delayed_work *next; };
#define DECLARE_WORK(n, f) struct work_struct n = { f }
#define schedule_work(w) ((w)->fn(w), true)
#define cancel_work_sync(w) ((void)(w))
#define INIT_DELAYED_WORK(w, f) ((w)->work.fn = (f), (w)->set = false)
bool cancel_delayed_work(struct delayed_work *w);
#define cancel_delayed_work_sync(w) cancel_delayed_work(w)
struct timer_list { int x; };

typedef int irqreturn_t;
#define IRQ_NONE 0
#define IRQ_HANDLED 1
#define IRQF_SHARED 0
int request_irq(unsigned irq, irqreturn_t (*fn)(int, void *), unsigned long flags, const char *name, void *dev);
void free_irq(unsigned irq, void *dev);
#define module_init(f) int lx_module_init(void) { return f(); }
#define module_exit(f) void lx_module_exit(void) { f(); }

/* ---- devices */
struct device_node;
struct device_driver { const char *name; const void *bus; struct module *owner; const void *pm; };
struct device {
	struct device *parent;
	struct device_node *of_node;
	const void *bus;
	struct device_driver *driver;
	void (*release)(struct device *dev);
	void *drvdata;
	u64 *dma_mask;
	u64 coherent_dma_mask;
};
static inline void *dev_get_drvdata(const struct device *d) { return d->drvdata; }
static inline void dev_set_drvdata(struct device *d, void *p) { d->drvdata = p; }
#define dev_name(d) "bcma"
struct platform_device { struct device dev; };
struct bcm47xx_wdt { u32 (*timer_set)(struct bcm47xx_wdt *w, u32 t); u32 (*timer_set_ms)(struct bcm47xx_wdt *w, u32 t); u32 max_timer_ms; void *driver_data; };
static inline void *bcm47xx_wdt_get_drvdata(struct bcm47xx_wdt *w) { return w->driver_data; }
#define platform_device_register_data(p, n, id, d, s) ((struct platform_device *)NULL)	/* (routers) */
#define PTR_ERR(p) ((long)(uintptr_t)(p))
typedef struct { int x; } pm_message_t;
typedef int pci_power_t;
/* (the older bus's parts: named in a structure, never used) */
struct ssb_pcicore { int x; };
struct ssb_mipscore { int x; };
struct ssb_extif { int x; };
struct gpio_chip { int x; };
#define PCI_VENDOR_ID 0

struct pci_dev {
	struct device dev;
	unsigned short vendor, device, subsystem_vendor, subsystem_device;
	u8 revision, bus, slot, fn;
	unsigned irq;
};
struct pci_device_id { u32 vendor, device, subvendor, subdevice; };
struct pci_driver {
	const char *name;
	const struct pci_device_id *id_table;
	int (*probe)(struct pci_dev *d, const struct pci_device_id *id);
	void (*remove)(struct pci_dev *d);
	struct device_driver driver;
};
#define PCI_ANY_ID (~0u)
#define PCI_DEVICE(v, d) .vendor = (v), .device = (d), .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID
#define PCI_DEVICE_SUB(v, d, sv, sd) .vendor = (v), .device = (d), .subvendor = (sv), .subdevice = (sd)
#define PCI_VENDOR_ID_BROADCOM 0x14e4
#define PCI_VENDOR_ID_APPLE 0x106b
#define PCI_VENDOR_ID_DELL 0x1028
#define PCI_VENDOR_ID_FOXCONN 0x105b
#define PCI_VENDOR_ID_HP 0x103c
#define to_pci_dev(d) container_of(d, struct pci_dev, dev)
int pci_register_driver(struct pci_driver *d);
#define pci_unregister_driver(d) ((void)(d))
int pci_read_config_dword_lx(struct pci_dev *d, int off, u32 *v);
int pci_write_config_dword_lx(struct pci_dev *d, int off, u32 v);
#define pci_read_config_dword pci_read_config_dword_lx
#define pci_write_config_dword pci_write_config_dword_lx
#define pci_enable_device(d) 0
#define pci_disable_device(d) ((void)(d))
#define pci_request_regions(d, n) 0
#define pci_release_regions(d) ((void)(d))
void pci_set_master(struct pci_dev *d);
#define pci_is_pcie(d) 1
void *pci_iomap(struct pci_dev *d, int bar, unsigned long len);
#define pci_iounmap(d, p) ((void)(p))
#define pci_set_drvdata(d, p) ((d)->dev.drvdata = (p))
#define pci_get_drvdata(d) ((d)->dev.drvdata)
#define ioremap(a, n) ((void *)NULL)
#define iounmap(p) ((void)(p))
#define SIMPLE_DEV_PM_OPS(...)

/* registers: through functions only in the simulation (modules/brcmsim) */
#ifdef BRCMSMAC_SIM
u32 sim_read(const volatile void *a, int size);
void sim_write(volatile void *a, u32 v, int size);
#define ioread8(a) ((u8)sim_read(a, 1))
#define ioread16(a) ((u16)sim_read(a, 2))
#define ioread32(a) sim_read(a, 4)
#define iowrite8(v, a) sim_write(a, v, 1)
#define iowrite16(v, a) sim_write(a, v, 2)
#define iowrite32(v, a) sim_write(a, v, 4)
#else
#define ioread8(a) (*(const volatile u8 *)(a))
#define ioread16(a) (*(const volatile u16 *)(a))
#define ioread32(a) (*(const volatile u32 *)(a))
#define iowrite8(v, a) (*(volatile u8 *)(a) = (v))
#define iowrite16(v, a) (*(volatile u16 *)(a) = (v))
#define iowrite32(v, a) (*(volatile u32 *)(a) = (v))
#endif
#define readl(a) ioread32(a)
#define writel(v, a) iowrite32(v, a)
static inline void ioread8_rep(const void *a, void *b, size_t n) { u8 *p = b; while (n--) *p++ = ioread8(a); }
static inline void ioread16_rep(const void *a, void *b, size_t n) { u16 *p = b; while (n--) *p++ = ioread16(a); }
static inline void ioread32_rep(const void *a, void *b, size_t n) { u32 *p = b; while (n--) *p++ = ioread32(a); }
static inline void iowrite8_rep(void *a, const void *b, size_t n) { const u8 *p = b; while (n--) { iowrite8(*p, a); p++; } }
static inline void iowrite16_rep(void *a, const void *b, size_t n) { const u16 *p = b; while (n--) { iowrite16(*p, a); p++; } }
static inline void iowrite32_rep(void *a, const void *b, size_t n) { const u32 *p = b; while (n--) { iowrite32(*p, a); p++; } }

/* ---- DMA: the bus address is the address */
enum dma_data_direction { DMA_BIDIRECTIONAL, DMA_TO_DEVICE, DMA_FROM_DEVICE };
#define DMA_BIT_MASK(n) (((n) == 64) ? ~0ULL : ((1ULL << (n)) - 1))
void *lx_dma_alloc(size_t n, dma_addr_t *pa);
void lx_dma_free(void *p);
#define dma_alloc_coherent(d, n, pa, f) lx_dma_alloc(n, pa)
#define dma_free_coherent(d, n, p, pa) lx_dma_free(p)
#define dma_map_single(d, p, n, dir) ((dma_addr_t)(uintptr_t)(p))
#define dma_unmap_single(d, pa, n, dir) barrier()
#define dma_mapping_error(d, pa) 0
#define dma_set_mask(d, m) 0
#define dma_set_coherent_mask(d, m) 0
#define dma_set_mask_and_coherent(d, m) 0

/* ---- Ethernet and 802.11 */
#define ETH_ALEN 6
#define ETH_HLEN 14
static inline bool is_multicast_ether_addr(const u8 *a) { return a[0] & 1; }
static inline bool is_zero_ether_addr(const u8 *a) { return !(a[0] | a[1] | a[2] | a[3] | a[4] | a[5]); }
static inline bool is_broadcast_ether_addr(const u8 *a) { return (a[0] & a[1] & a[2] & a[3] & a[4] & a[5]) == 0xff; }
static inline bool is_valid_ether_addr(const u8 *a) { return !is_multicast_ether_addr(a) && !is_zero_ether_addr(a); }

/* ---- packets */
struct sk_buff {
	struct sk_buff *next, *prev;
	u8 *head, *data;
	unsigned len, size;
	u16 queue_mapping;
	u32 priority;
	u16 protocol;
	void *cookie;			/* linux.c: a frame net80211 waits to hear about */
	u8 cb[48] __aligned(8);
};
struct sk_buff_head { struct sk_buff *next, *prev; u32 qlen; spinlock_t lock; };
struct sk_buff *dev_alloc_skb(unsigned n);
void lx_free_skb(struct sk_buff *p);
#define dev_kfree_skb_any(p) lx_free_skb(p)
#define kfree_skb(p) lx_free_skb(p)
static inline u8 *skb_push(struct sk_buff *p, unsigned n)
{
	WARN_ON((unsigned)(p->data - p->head) < n);
	p->data -= n; p->len += n;
	return p->data;
}
static inline u8 *skb_pull(struct sk_buff *p, unsigned n)
{
	if (n > p->len)
		return NULL;
	p->len -= n;
	return p->data += n;
}
static inline u8 *skb_put(struct sk_buff *p, unsigned n)
{
	u8 *t = p->data + p->len;
	WARN_ON((unsigned)(t - p->head) + n > p->size);
	p->len += n;
	return t;
}
static inline void skb_reserve(struct sk_buff *p, unsigned n) { p->data += n; }
static inline void __skb_trim(struct sk_buff *p, unsigned n) { p->len = n; }
static inline void skb_trim(struct sk_buff *p, unsigned n) { if (p->len > n) p->len = n; }
static inline unsigned skb_tailroom(const struct sk_buff *p) { return p->size - (p->data - p->head) - p->len; }
#define skb_is_nonlinear(p) 0
#define skb_get_queue_mapping(p) ((p)->queue_mapping)
static inline void skb_queue_head_init(struct sk_buff_head *q) { q->next = q->prev = (struct sk_buff *)q; q->qlen = 0; }
static inline int skb_queue_empty(const struct sk_buff_head *q) { return q->next == (const struct sk_buff *)q; }
#define skb_queue_len(q) ((q)->qlen)
static inline struct sk_buff *skb_peek(const struct sk_buff_head *q) { return skb_queue_empty(q) ? NULL : q->next; }
static inline struct sk_buff *skb_peek_tail(const struct sk_buff_head *q) { return skb_queue_empty(q) ? NULL : q->prev; }
static inline void lx_skb_link(struct sk_buff *p, struct sk_buff *a, struct sk_buff *b, struct sk_buff_head *q)
{
	p->prev = a; p->next = b; a->next = p; b->prev = p; q->qlen++;
}
static inline void skb_queue_tail(struct sk_buff_head *q, struct sk_buff *p) { lx_skb_link(p, q->prev, (struct sk_buff *)q, q); }
static inline void skb_queue_head(struct sk_buff_head *q, struct sk_buff *p) { lx_skb_link(p, (struct sk_buff *)q, q->next, q); }
static inline void skb_unlink(struct sk_buff *p, struct sk_buff_head *q)
{
	p->next->prev = p->prev; p->prev->next = p->next; p->next = p->prev = NULL; q->qlen--;
}
#define __skb_unlink skb_unlink
#define __skb_queue_tail skb_queue_tail
static inline struct sk_buff *skb_dequeue(struct sk_buff_head *q)
{
	struct sk_buff *p = skb_peek(q);
	if (p)
		skb_unlink(p, q);
	return p;
}
static inline struct sk_buff *skb_dequeue_tail(struct sk_buff_head *q)
{
	struct sk_buff *p = skb_peek_tail(q);
	if (p)
		skb_unlink(p, q);
	return p;
}
static inline void skb_queue_splice_tail(struct sk_buff_head *l, struct sk_buff_head *h)
{
	struct sk_buff *p;
	while ((p = skb_dequeue(l)))
		skb_queue_tail(h, p);
}
#define skb_queue_walk(q, p) for (p = (q)->next; p != (struct sk_buff *)(q); p = p->next)
#define skb_queue_walk_safe(q, p, t) \
	for (p = (q)->next, t = p->next; p != (struct sk_buff *)(q); p = t, t = p->next)

/* ---- firmware */
struct firmware { size_t size; const u8 *data; };
int request_firmware(const struct firmware **fw, const char *name, struct device *d);
void release_firmware(const struct firmware *fw);

struct led_classdev { int x; };

#include "mac80211.h"

#endif
