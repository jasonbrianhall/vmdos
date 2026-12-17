/* vmdlib: the C library of vmdos modules. See vmdlib.h. */
#include "vmdlib.h"

const struct vmd_kapi *K;

/* ---- heap: first fit over one block, with coalescing ---- */
struct blk { uint32_t size, free; struct blk *next, *prev; };   /* 16 bytes: payloads stay 16-aligned */
#define B_FREE 0xF4EEB10Cu                 /* (blk.free: marks, so a double or stray free is caught) */
#define B_USED 0xA110C8EDu
static unsigned bad_frees;
static struct blk *heap;
static uint32_t heap_len;

int vmdlib_init(const struct vmd_kapi *k, uint32_t heap_bytes)
{
    K = k;
    if (k->abi != VMD_ABI) return -1;
    heap_bytes = (heap_bytes + 4095) & ~4095u;
    heap = k->page_alloc(heap_bytes);
    if (!heap) return -2;
    heap_len = heap_bytes;
    heap->size = heap_bytes - sizeof *heap;
    heap->free = B_FREE;
    heap->next = heap->prev = 0;
    return 0;
}

void vmdlib_heap(uint32_t *used, uint32_t *nused, uint32_t *free_, uint32_t *largest)
{
    *used = *nused = *free_ = *largest = 0;
    for (struct blk *b = heap; b; b = b->next) {
        if (b->free == B_FREE) { *free_ += b->size; if (b->size > *largest) *largest = b->size; }
        else { *used += b->size; (*nused)++; }
    }
}

void vmdlib_exit(void)
{
    if (heap) K->page_free(heap, heap_len);
    heap = 0;
}

void *malloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!n) n = 16;
    for (struct blk *b = heap; b; b = b->next) {
        if (b->free != B_FREE || b->size < n) continue;
        if (b->size >= n + sizeof *b + 16) {
            struct blk *r = (struct blk *)((uint8_t *)(b + 1) + n);
            r->size = b->size - n - sizeof *b;
            r->free = B_FREE;
            r->next = b->next; r->prev = b;
            if (b->next) b->next->prev = r;
            b->next = r;
            b->size = n;
        }
        b->free = B_USED;
        return b + 1;
    }
    if (K) K->log("vmdlib: out of heap (%u bytes wanted)\n", (unsigned)n);
    return 0;
}

void free(void *p)
{
    if (!p) return;
    struct blk *b = (struct blk *)p - 1;
    if (b->free != B_USED) {                 /* freed twice, or never ours: leave the heap alone */
        if (K && bad_frees++ < 8)
            K->log("vmdlib: bad free of %p (%s), from %p\n", p, b->free == B_FREE ? "freed already" : "not allocated",
                   __builtin_return_address(0));
        return;
    }
    b->free = B_FREE;
    if (b->next && b->next->free == B_FREE) {
        b->size += sizeof *b + b->next->size;
        b->next = b->next->next;
        if (b->next) b->next->prev = b;
    }
    if (b->prev && b->prev->free == B_FREE) {
        struct blk *a = b->prev;
        a->size += sizeof *b + b->size;
        a->next = b->next;
        if (a->next) a->next->prev = a;
    }
}

void *zalloc(size_t n) { void *p = malloc(n); if (p) memset(p, 0, n); return p; }
void *calloc(size_t n, size_t m) { return zalloc(n * m); }
void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    struct blk *b = (struct blk *)p - 1;
    if (b->size >= n) return p;
    void *q = malloc(n);
    if (q) { memcpy(q, p, b->size); free(p); }
    return q;
}

/* DMA: straight from the kernel's pages (page-aligned covers any align up to 4 KiB) */
void *dma_alloc(size_t n, size_t align)
{
    (void)align;
    return K->page_alloc((n + 4095) & ~(size_t)4095);
}
void dma_free(void *p, size_t n) { if (p) K->page_free(p, (n + 4095) & ~(size_t)4095); }

/* ---- strings ---- */
void *memcpy(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; return d; }
void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *a = d; const uint8_t *b = s;
    if (a < b) while (n--) *a++ = *b++;
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void *memset(void *d, int c, size_t n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)c; return d; }
int memcmp(const void *x, const void *y, size_t n)
{
    const uint8_t *a = x, *b = y;
    for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
size_t strnlen(const char *s, size_t m) { size_t n = 0; while (n < m && s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return (uint8_t)*a - (uint8_t)*b; }
int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) { if (*a != *b) return (uint8_t)*a - (uint8_t)*b; if (!*a) return 0; }
    return 0;
}
int tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int toupper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
int strcasecmp(const char *a, const char *b)
{
    while (*a && tolower(*a) == tolower(*b)) a++, b++;
    return tolower((uint8_t)*a) - tolower((uint8_t)*b);
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) ; return r; }
char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
char *strchr(const char *s, int c) { for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return 0; } }
char *strrchr(const char *s, int c) { const char *r = 0; for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; } }
char *strstr(const char *h, const char *n)
{
    size_t l = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, l)) return (char *)h;
    return l ? 0 : (char *)h;
}
char *strdup(const char *s) { size_t l = strlen(s) + 1; char *d = malloc(l); if (d) memcpy(d, s, l); return d; }
int isspace(int c) { return c == ' ' || (c >= 9 && c <= 13); }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isprint(int c) { return c >= 32 && c < 127; }
unsigned long strtoul(const char *s, char **end, int base)
{
    unsigned long v = 0;
    while (isspace(*s)) s++;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
    if (!base) base = 10;
    for (;; s++) {
        int d = isdigit(*s) ? *s - '0' : isxdigit(*s) ? tolower(*s) - 'a' + 10 : 99;
        if (d >= base) break;
        v = v * base + d;
    }
    if (end) *end = (char *)s;
    return v;
}

/* ---- formatting: %d %i %u %x %X %p %s %c %%, with - 0 width .prec l ll z h ---- */
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
    size_t o = 0;
#define PUT(ch) do { if (o + 1 < n) buf[o] = (ch); o++; } while (0)
    for (; *fmt; fmt++) {
        if (*fmt != '%') { PUT(*fmt); continue; }
        fmt++;
        int left = 0, zero = 0, width = 0, prec = -1, lng = 0, alt = 0;
        for (;; fmt++) {
            if (*fmt == '-') left = 1; else if (*fmt == '0') zero = 1; else if (*fmt == '#') alt = 1;
            else if (*fmt == ' ' || *fmt == '+') ; else break;
        }
        if (*fmt == '*') { width = va_arg(ap, int); fmt++; }
        else while (isdigit(*fmt)) width = width * 10 + *fmt++ - '0';
        if (*fmt == '.') { fmt++; prec = 0; if (*fmt == '*') { prec = va_arg(ap, int); fmt++; } else while (isdigit(*fmt)) prec = prec * 10 + *fmt++ - '0'; }
        while (*fmt == 'l' || *fmt == 'h' || *fmt == 'z' || *fmt == 'j' || *fmt == 't') { if (*fmt == 'l') lng++; fmt++; }
        char tmp[24]; const char *s = tmp; int len = 0, neg = 0;
        switch (*fmt) {
        case 'c': tmp[0] = (char)va_arg(ap, int); len = 1; break;
        case 's': s = va_arg(ap, const char *); if (!s) s = "(null)"; len = (int)strlen(s); if (prec >= 0 && len > prec) len = prec; break;
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'p': case 'o': {
            unsigned long long v; int base = *fmt == 'x' || *fmt == 'X' || *fmt == 'p' ? 16 : *fmt == 'o' ? 8 : 10;
            if (*fmt == 'p') { v = (uintptr_t)va_arg(ap, void *); alt = 1; }
            else if (*fmt == 'd' || *fmt == 'i') {
                long long x = lng >= 2 ? va_arg(ap, long long) : lng ? va_arg(ap, long) : va_arg(ap, int);
                if (x < 0) { neg = 1; v = (unsigned long long)-x; } else v = (unsigned long long)x;
            } else v = lng >= 2 ? va_arg(ap, unsigned long long) : lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
            const char *dig = *fmt == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            char *e = tmp + sizeof tmp; char *p = e;
            do { *--p = dig[v % base]; v /= base; } while (v);
            while (prec > 0 && e - p < prec) *--p = '0';
            if (alt && base == 16 && *fmt == 'p') { *--p = 'x'; *--p = '0'; }
            if (neg) *--p = '-';
            s = p; len = (int)(e - p);
            break; }
        case '%': tmp[0] = '%'; len = 1; break;
        default: tmp[0] = '%'; tmp[1] = *fmt; len = 2; if (!*fmt) { fmt--; len = 1; } break;
        }
        int pad = width > len ? width - len : 0;
        if (!left) while (pad--) PUT(zero && *fmt != 's' ? '0' : ' ');
        for (int i = 0; i < len; i++) PUT(s[i]);
        if (left) while (pad-- > 0) PUT(' ');
    }
    if (n) buf[o < n ? o : n - 1] = 0;
#undef PUT
    return (int)o;
}

int snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

int printf(const char *fmt, ...)
{
    char b[256];
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    K->log("%s", b);
    return r;
}
