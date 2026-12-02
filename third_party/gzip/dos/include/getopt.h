/* getopt_long for gzip on DOS: gzip-dos.c (DJGPP has only getopt) */
#ifndef GZIP_DOS_GETOPT_H
#define GZIP_DOS_GETOPT_H
#include <unistd.h>
struct option { const char *name; int has_arg; int *flag; int val; };
#define no_argument 0
#define required_argument 1
#define optional_argument 2
int getopt_long (int, char *const *, const char *, const struct option *, int *);
#endif
