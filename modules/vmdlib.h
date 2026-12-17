/* vmdlib: the little C library every vmdos module links in (modules/vmdlib.c).
   The kernel gives modules only struct vmd_kapi; this turns it into the
   usual names. */
#ifndef VMDLIB_H
#define VMDLIB_H
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "../src/vmd.h"

extern const struct vmd_kapi *K;    /* set by vmdlib_init (call it first in init) */
int vmdlib_init(const struct vmd_kapi *k, uint32_t heap_bytes);   /* 0: ok */
void vmdlib_exit(void);              /* give the heap back (init failing) */
void vmdlib_heap(uint32_t *used, uint32_t *nused, uint32_t *free_, uint32_t *largest);   /* bytes, blocks */

void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t n);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
int strcasecmp(const char *a, const char *b);
char *strcpy(char *d, const char *s);
char *strncpy(char *d, const char *s, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *h, const char *n);
char *strdup(const char *s);
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int snprintf(char *buf, size_t n, const char *fmt, ...);
int printf(const char *fmt, ...);   /* the kernel log */
unsigned long strtoul(const char *s, char **end, int base);
int isspace(int c);
int isdigit(int c);
int isxdigit(int c);
int isprint(int c);
int tolower(int c);
int toupper(int c);

/* the module's heap (one block from the kernel at init) */
void *malloc(size_t n);
void *zalloc(size_t n);
void *calloc(size_t n, size_t m);
void *realloc(void *p, size_t n);
void free(void *p);
/* DMA memory: physically contiguous, aligned, identity-mapped (bus address = pointer) */
void *dma_alloc(size_t n, size_t align);
void dma_free(void *p, size_t n);

static inline uint32_t vmd_ticks(void) { return *K->ticks; }   /* ms */
static inline void udelay(uint32_t us) { K->udelay(us); }
static inline void mdelay(uint32_t ms) { while (ms--) K->udelay(1000); }

#endif
