/* gzip-dos.c -- what GNU gzip takes from gnulib, for DOS (DJGPP): getopt_long
   (with GNU's argument permutation), xmalloc, last_component, crc32_update,
   quoting of names in messages, streamsavedir, stdopen, yesno, and
   fdutimens (INT 21h 5701h on the open file, as DOS keeps times).

   Files are binary; the console (stdin, stdout, stderr when they are the
   screen and keyboard) stays text, as sbase's tools do. */
#include <config.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <dos.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <stdint.h>
#include <getopt.h>
#include "dirname.h"
#include "quotearg.h"
#include "savedir.h"
#include "stdopen.h"
#include "yesno.h"
#include "crc.h"
#include "utimens.h"
#include "xalloc.h"

extern char *program_name;

int _fmode = O_BINARY;

static void __attribute__ ((constructor))
dos_modes (void)
{
  int fd;
  for (fd = 0; fd < 3; fd++)
    setmode (fd, isatty (fd) ? O_TEXT : O_BINARY);
}

/* ------------------------------------------------------------------ */
void *
xmalloc (size_t n)
{
  void *p = malloc (n ? n : 1);
  if (!p)
    xalloc_die ();
  return p;
}

void *
xcalloc (size_t n, size_t s)
{
  void *p = calloc (n ? n : 1, s ? s : 1);
  if (!p)
    xalloc_die ();
  return p;
}

char *
last_component (char const *name)
{
  char const *base = name + FILE_SYSTEM_PREFIX_LEN (name);
  char const *p;
  int last_was_slash = 0;
  while (ISSLASH (*base))
    base++;
  for (p = base; *p; p++)
    {
      if (ISSLASH (*p))
        last_was_slash = 1;
      else if (last_was_slash)
        {
          base = p;
          last_was_slash = 0;
        }
    }
  return (char *) base;
}

/* ------------------------------------------------------------------ */
uint32_t
crc32_update (uint32_t crc, char const *buf, size_t len)
{
  static uint32_t table[256];
  if (!table[1])
    {
      uint32_t i, j, c;
      for (i = 0; i < 256; i++)
        {
          for (c = i, j = 0; j < 8; j++)
            c = c & 1 ? 0xedb88320 ^ (c >> 1) : c >> 1;
          table[i] = c;
        }
    }
  crc = ~crc;
  while (len--)
    crc = table[(crc ^ (unsigned char) *buf++) & 0xff] ^ (crc >> 8);
  return ~crc;
}

/* Names in messages: as they are, in quotes if they have a space or
   something that isn't printable.  */
char *
quotearg_n_style_colon (int n, enum quoting_style s, char const *arg)
{
  static char *buf[4];
  char const *p;
  char *q;
  int plain = *arg != '\0';
  (void) s;
  for (p = arg; *p; p++)
    if ((unsigned char) *p <= ' ' || *p == '\'' || *p == ':' || *p == 0x7f)
      plain = 0;
  if (plain)
    return (char *) arg;
  n &= 3;
  free (buf[n]);
  buf[n] = q = xmalloc (4 * strlen (arg) + 3);
  *q++ = '\'';
  for (p = arg; *p; p++)
    {
      if (*p == '\'')
        {
          memcpy (q, "'\\''", 4);
          q += 4;
        }
      else
        *q++ = (unsigned char) *p < ' ' || *p == 0x7f ? '?' : *p;
    }
  *q++ = '\'';
  *q = '\0';
  return buf[n];
}

/* The names in a directory, each ending in a NUL, then an empty one
   (gzip closes DIRP). */
char *
streamsavedir (DIR *dirp, enum savedir_option option)
{
  size_t used = 0, size = 512;
  char *names = xmalloc (size);
  struct dirent *e;
  (void) option;
  while ((e = readdir (dirp)))
    {
      size_t len = strlen (e->d_name) + 1;
      if (len == 2 && e->d_name[0] == '.')
        continue;
      if (len == 3 && e->d_name[0] == '.' && e->d_name[1] == '.')
        continue;
      while (size - used <= len)
        {
          names = realloc (names, size *= 2);
          if (!names)
            xalloc_die ();
        }
      memcpy (names + used, e->d_name, len);
      used += len;
    }
  names[used] = '\0';
  return names;
}

/* stdin, stdout and stderr open (gzip writes to one, reads another) */
int
stdopen (void)
{
  int fd;
  for (fd = 0; fd < 3; fd++)
    if (fcntl (fd, F_GETFD) < 0)
      {
        int new = open ("NUL", fd ? O_WRONLY : O_RDONLY);
        if (new < 0)
          return errno;
        if (new != fd)
          {
            dup2 (new, fd);
            close (new);
          }
      }
  return 0;
}

bool
yesno (void)
{
  int c = getchar (), r = c == 'y' || c == 'Y';
  while (c != EOF && c != '\n')
    c = getchar ();
  return r;
}

/* The modification time of the file open as FD (DOS has no access time
   to set): INT 21h 5701h, which DOS keeps when the file is closed. */
int
fdutimens (int fd, char const *file, struct timespec const ts[2])
{
  time_t t = ts ? ts[1].tv_sec : time (NULL);
  struct tm *tm = localtime (&t);
  unsigned date, tim;
  (void) file;
  if (!tm || tm->tm_year < 80)
    {
      errno = EINVAL;
      return -1;
    }
  date = ((tm->tm_year - 80) << 9) | ((tm->tm_mon + 1) << 5) | tm->tm_mday;
  tim = (tm->tm_hour << 11) | (tm->tm_min << 5) | (tm->tm_sec / 2);
  if (_dos_setftime (fd, date, tim) != 0)
    {
      errno = EACCES;
      return -1;
    }
  return 0;
}

/* ------------------------------------------------------------------ */
/* getopt_long, as GNU's: options and file names in any order (the names
   are moved after the options), --name and --name=value with unambiguous
   abbreviations, -abc, -bVALUE and -b VALUE, and -- to end the options.
   optind = 1 (or 0) starts again.  */
static char *nextchar;
static int last_optind = -1;

static int
is_opt (char const *a)
{
  return a[0] == '-' && a[1] != '\0';
}

/* Move argv[from] to argv[to] (to < from), the ones between one on. */
static void
rotate (char *const *argv_c, int to, int from)
{
  char **argv = (char **) argv_c;
  char *a = argv[from];
  memmove (argv + to + 1, argv + to, (from - to) * sizeof *argv);
  argv[to] = a;
}

int
getopt_long (int argc, char *const *argv, const char *shortopts,
             const struct option *longopts, int *longind)
{
  const char *o;
  int c;
  if (optind == 0)
    optind = 1;
  if (optind != last_optind)
    nextchar = NULL;
  optarg = NULL;
  if (*shortopts == '+' || *shortopts == '-')
    shortopts++;
  if (*shortopts == ':')
    shortopts++;

  if (!nextchar || !*nextchar)
    {
      int j;
      nextchar = NULL;
      if (optind >= argc)
        goto done;
      /* the next option, before the names */
      for (j = optind; j < argc && !is_opt (argv[j]); j++)
        ;
      if (j == argc)
        goto done;
      if (j > optind)
        {
          int needs = 0;
          char const *a = argv[j];
          /* an option's argument comes along with it */
          if (a[1] == '-' && a[2])
            {
              const struct option *l;
              size_t n = strcspn (a + 2, "=");
              if (!a[2 + n])
                for (l = longopts; l->name; l++)
                  if (!strncmp (l->name, a + 2, n) && l->has_arg == required_argument)
                    needs = 1;
            }
          else if (a[1] != '-')
            {
              char const *q;
              for (q = a + 1; *q; q++)
                if ((o = strchr (shortopts, *q)) && o[1] == ':')
                  {
                    needs = !q[1] && o[2] != ':';
                    break;
                  }
            }
          rotate (argv, optind, j);
          if (needs && j + 1 < argc)
            rotate (argv, optind + 1, j + 1);
        }
      if (!strcmp (argv[optind], "--"))
        {
          optind++;
          goto done;
        }
      if (argv[optind][1] == '-')
        {
          /* --long */
          char *name = argv[optind] + 2;
          size_t n = strcspn (name, "=");
          const struct option *l, *hit = NULL;
          int ambiguous = 0;
          for (l = longopts; l->name; l++)
            if (!strncmp (l->name, name, n))
              {
                if (strlen (l->name) == n)
                  {
                    hit = l;
                    ambiguous = 0;
                    break;
                  }
                if (hit && (hit->has_arg != l->has_arg || hit->flag != l->flag
                            || hit->val != l->val))
                  ambiguous = 1;
                if (!hit)
                  hit = l;
              }
          optind++;
          if (ambiguous || !hit)
            {
              if (opterr)
                fprintf (stderr, "%s: %s option '--%.*s'\n", argv[0],
                         ambiguous ? "ambiguous" : "unrecognized", (int) n, name);
              optopt = 0;
              c = '?';
              goto out;
            }
          if (name[n] == '=')
            {
              if (hit->has_arg == no_argument)
                {
                  if (opterr)
                    fprintf (stderr, "%s: option '--%s' doesn't allow an argument\n",
                             argv[0], hit->name);
                  optopt = hit->val;
                  c = '?';
                  goto out;
                }
              optarg = name + n + 1;
            }
          else if (hit->has_arg == required_argument)
            {
              if (optind >= argc)
                {
                  if (opterr)
                    fprintf (stderr, "%s: option '--%s' requires an argument\n",
                             argv[0], hit->name);
                  optopt = hit->val;
                  c = '?';
                  goto out;
                }
              optarg = argv[optind++];
            }
          if (longind)
            *longind = hit - longopts;
          if (hit->flag)
            {
              *hit->flag = hit->val;
              c = 0;
            }
          else
            c = hit->val;
          goto out;
        }
      nextchar = argv[optind] + 1;
      optind++;
    }

  c = (unsigned char) *nextchar++;
  o = c == ':' ? NULL : strchr (shortopts, c);
  if (!o)
    {
      if (opterr)
        fprintf (stderr, "%s: invalid option -- '%c'\n", argv[0], c);
      optopt = c;
      c = '?';
      goto out;
    }
  if (o[1] == ':')
    {
      if (*nextchar)
        optarg = nextchar;
      else if (o[2] != ':')
        {
          if (optind >= argc)
            {
              if (opterr)
                fprintf (stderr, "%s: option requires an argument -- '%c'\n",
                         argv[0], c);
              optopt = c;
              c = '?';
              nextchar = NULL;
              goto out;
            }
          optarg = argv[optind++];
        }
      nextchar = NULL;
    }
 out:
  last_optind = optind;
  return c;
 done:
  last_optind = optind;
  return -1;
}

char *
xstrdup (char const *s)
{
  return strcpy (xmalloc (strlen (s) + 1), s);
}
