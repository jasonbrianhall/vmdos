/* gzip-dos.h -- what GNU gzip wants from gnulib, for DOS (DJGPP); config.h
   includes it.  gzip is built as on Unix (.gz, long names: DOSLFN); see
   gzip-dos.c for the functions. */
#ifndef GZIP_DOS_H
#define GZIP_DOS_H

/* gzip's tailor.h has its 8.3 MSDOS mode on __MSDOS__ (file.tar -> file.taz,
   no .gz): vmdos has long names, so gzip is the Unix one. */
#undef __MSDOS__
#undef MSDOS
#undef __MSDOS
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include <unistd.h>

/* DJGPP has no struct timespec */
#ifndef GZIP_DOS_TIMESPEC_T
#define GZIP_DOS_TIMESPEC_T
struct timespec { time_t tv_sec; long tv_nsec; };
#endif
#define static_assert(e) _Static_assert (e, #e)
#ifndef S_ISVTX
# define S_ISVTX 01000
#endif
#define AT_FDCWD (-100)
#define fdatasync(fd) fsync (fd)
char *xstrdup (char const *);

#define _GL_ATTRIBUTE_MAYBE_UNUSED __attribute__ ((__unused__))
#define _GL_ATTRIBUTE_PURE __attribute__ ((__pure__))
#define _GL_ATTRIBUTE_CONST __attribute__ ((__const__))
#define _GL_ATTRIBUTE_NODISCARD __attribute__ ((__warn_unused_result__))
#define _GL_ATTRIBUTE_MALLOC __attribute__ ((__malloc__))
#define _GL_ATTRIBUTE_DEALLOC(f, i)
#define _GL_ATTRIBUTE_DEALLOC_FREE
#define _GL_ATTRIBUTE_ALLOC_SIZE(args) __attribute__ ((__alloc_size__ args))
#define _GL_ATTRIBUTE_RETURNS_NONNULL __attribute__ ((__returns_nonnull__))
#define _GL_ATTRIBUTE_FORMAT(spec) __attribute__ ((__format__ spec))
#define _GL_ATTRIBUTE_NONNULL(args) __attribute__ ((__nonnull__ args))
#define _GL_ATTRIBUTE_COLD __attribute__ ((__cold__))
#define _GL_ATTRIBUTE_FALLTHROUGH __attribute__ ((__fallthrough__))
#define _GL_ATTRIBUTE_NOTHROW
#define _GL_UNUSED __attribute__ ((__unused__))
#define _GL_INLINE_HEADER_BEGIN
#define _GL_INLINE_HEADER_END
#define _GL_INLINE static inline
#define _GL_EXTERN_INLINE static inline
#define _GL_ARG_NONNULL(params) __attribute__ ((__nonnull__ params))
#define _Noreturn __attribute__ ((__noreturn__))
#define _GL_GNUC_PREREQ(major, minor) \
  ((major) < __GNUC__ + ((minor) <= __GNUC_MINOR__))
#define _GL_HAS_ATTRIBUTE(attr) __has_attribute (__##attr##__)
#define _GL_HAS_BUILTIN_ADD_OVERFLOW 1
#define _GL_HAS_BUILTIN_MUL_OVERFLOW 1
#define _GL_HAS_BUILTIN_OVERFLOW_P 1
#ifndef FALLTHROUGH
# define FALLTHROUGH __attribute__ ((__fallthrough__))
#endif
#ifndef S_IRWXUGO
# define S_IRWXUGO (S_IRWXU | S_IRWXG | S_IRWXO)
#endif
#ifndef O_BINARY
# include <fcntl.h>
#endif
#ifndef O_NOFOLLOW
# define O_NOFOLLOW 0
#endif
#ifndef O_NONBLOCK
# define O_NONBLOCK 0
#endif
#ifndef O_NOCTTY
# define O_NOCTTY 0
#endif
#ifndef O_DIRECTORY
# define O_DIRECTORY 0
#endif
#ifndef O_SEARCH
# define O_SEARCH O_RDONLY
#endif
#ifndef SA_NOCLDSTOP
# define SA_NOCLDSTOP 0
#endif
#endif
