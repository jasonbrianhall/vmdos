/* DOS keeps file times to the 2 seconds: no nanoseconds */
#include <sys/stat.h>
#include "timespec.h"
static inline struct timespec get_stat_mtime (struct stat const *st)
{ return make_timespec (st->st_mtime, 0); }
static inline struct timespec get_stat_atime (struct stat const *st)
{ return make_timespec (st->st_atime, 0); }
