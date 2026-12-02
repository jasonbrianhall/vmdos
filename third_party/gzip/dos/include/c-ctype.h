#include <stdbool.h>
static inline bool c_isgraph (int c) { return '!' <= c && c <= '~'; }
static inline int c_tolower (int c) { return 'A' <= c && c <= 'Z' ? c - 'A' + 'a' : c; }
