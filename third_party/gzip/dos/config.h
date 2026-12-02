/* config.h for GNU gzip on DOS (DJGPP), in place of what configure makes
   (tools/build-gzip.sh; GZIP_VERSION comes from there). */
#define PACKAGE "gzip"
#define PACKAGE_NAME "gzip"
#define PACKAGE_BUGREPORT "bug-gzip@gnu.org"
#define PACKAGE_STRING "gzip " GZIP_VERSION
#define PACKAGE_VERSION GZIP_VERSION
#define VERSION GZIP_VERSION
#define _QUOTEARG_AVOID_UCHAR_H 1
#define GNULIB_NO_VLA 1
#define HAVE_CHOWN 1
#define HAVE_FCHMOD 1
#define HAVE_FCHOWN 1
#define HAVE_OPENDIR 1
#define HAVE_FDOPENDIR 0
#define HAVE_OPENAT 0
#define HAVE_UNLINKAT 0
#define HAVE_DECL_GETENV 1
#define ENABLE_NLS 0
#define NO_ASM 1
#define UNLINK_READONLY_BUG 1
/* No links on DOS: gunzip and zcat are copies of gzip that go by their name */
#define GNU_STANDARD 0
#include "gzip-dos.h"
