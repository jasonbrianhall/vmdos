#include <time.h>
#ifndef GZIP_DOS_TIMESPEC
#define GZIP_DOS_TIMESPEC
enum { TIMESPEC_HZ = 1000000000 };
#define TIMESPEC_RESOLUTION TIMESPEC_HZ
static inline struct timespec make_timespec (time_t s, long ns)
{ struct timespec r; r.tv_sec = s; r.tv_nsec = ns; return r; }
static inline int timespec_cmp (struct timespec a, struct timespec b)
{ return a.tv_sec < b.tv_sec ? -1 : a.tv_sec > b.tv_sec ? 1
         : (a.tv_nsec > b.tv_nsec) - (a.tv_nsec < b.tv_nsec); }
#endif
