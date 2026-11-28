/* vmdos: every file of e2fsprogs gets this first (-include), for DJGPP */
#ifndef DOSE2FS_H
#define DOSE2FS_H
#include <errno.h>
#ifndef EOPNOTSUPP
#define EOPNOTSUPP ENOSYS
#endif
#ifndef ECANCELED
#define ECANCELED EINTR
#endif
#ifndef ENOTSUP
#define ENOTSUP EOPNOTSUPP
#endif
/* no sockets in DOS: a type no file has (DJGPP's types differ from Linux's;
   e2fsprogs uses its own LINUX_S_* for what is on the disk) */
#ifndef S_IFSOCK
#define S_IFSOCK 0xC000
#define S_ISSOCK(m) (((m) & 0xF000) == 0xC000)
#endif
/* scandir and alphasort (mke2fs -d): dos/lxdev.c */
struct dirent;
int scandir(const char *dir, struct dirent ***list, int (*sel)(const struct dirent *),
            int (*cmp)(const struct dirent **, const struct dirent **));
int alphasort(const struct dirent **a, const struct dirent **b);
#endif
