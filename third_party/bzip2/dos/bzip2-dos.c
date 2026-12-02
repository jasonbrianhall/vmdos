/* bzip2-dos.c -- bzip2 on DOS (DJGPP), built as on Unix (BZ_UNIX):

   Files are binary, and so are stdin and stdout unless they are the screen
   and keyboard (bzip2 -c, bzcat, tar -j through a temporary file).

   fchmod: bzip2 gives the new file the old one's mode with fchmod on the
   open file, and stops with an I/O error when that fails, as DJGPP's does
   on DOS.  DOS has only the read-only attribute and bzip2 has just written
   the file: there's nothing to set.

   Messages say "bzip2:", not "bzip2.exe:" (bzip2 names itself after
   argv[0]; bunzip2 and bzcat still go by theirs). */
#include <crt0.h>
#include <dos.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <utime.h>
#include <io.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int _fmode = O_BINARY;

static void __attribute__ ((constructor))
dos_modes (void)
{
  int fd;
  size_t n;
  char *a = __crt0_argv ? __crt0_argv[0] : NULL;
  for (fd = 0; fd < 3; fd++)
    setmode (fd, isatty (fd) ? O_TEXT : O_BINARY);
  if (a && (n = strlen (a)) > 4 && !strcasecmp (a + n - 4, ".exe"))
    a[n - 4] = '\0';
}

int
fchmod (int fd, mode_t mode)
{
  (void) fd;
  (void) mode;
  return 0;
}

int
utime (const char *file, const struct utimbuf *times)
{
  time_t t = times ? times->modtime : time (NULL);
  struct tm *tm = localtime (&t);
  int fd, r;
  if (!tm || tm->tm_year < 80)
    {
      errno = EINVAL;
      return -1;
    }
  if ((fd = open (file, O_RDWR)) < 0)
    return -1;
  r = _dos_setftime (fd, ((tm->tm_year - 80) << 9) | ((tm->tm_mon + 1) << 5) | tm->tm_mday,
                     (tm->tm_hour << 11) | (tm->tm_min << 5) | (tm->tm_sec / 2));
  close (fd);
  if (r)
    {
      errno = EACCES;
      return -1;
    }
  return 0;
}
