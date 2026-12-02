/* xz-dos.h -- every xz file gets it first (tools/build-xz.sh), with
   HAVE_FUTIMES: xz-dos.c's futimes in place of DJGPP's utimes. */
#ifndef __ASSEMBLER__
#include <sys/time.h>
int futimes (int, const struct timeval [2]);
#endif
