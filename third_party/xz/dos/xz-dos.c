/* xz-dos.c -- futimes for xz on DOS (DJGPP), which has none: the new file
   gets the old one's time on the open file (INT 21h 5701h, which DOS keeps
   when it's closed).  xz's DJGPP build would use utimes by name, before
   it closes the file: DOS sets the time again when it does, and with
   DOSLFN DJGPP's utimes fails. */
#include <dos.h>
#include <errno.h>
#include <time.h>
#include "xz-dos.h"

int
futimes (int fd, const struct timeval tv[2])
{
  time_t t = tv ? tv[1].tv_sec : time (NULL);
  struct tm *tm = localtime (&t);
  if (!tm || tm->tm_year < 80)
    {
      errno = EINVAL;
      return -1;
    }
  if (_dos_setftime (fd, ((tm->tm_year - 80) << 9) | ((tm->tm_mon + 1) << 5) | tm->tm_mday,
                     (tm->tm_hour << 11) | (tm->tm_min << 5) | (tm->tm_sec / 2)))
    {
      errno = EACCES;
      return -1;
    }
  return 0;
}
