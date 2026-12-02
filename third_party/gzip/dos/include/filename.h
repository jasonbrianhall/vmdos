#define ISSLASH(c) ((c) == '/' || (c) == '\\')
#define FILE_SYSTEM_PREFIX_LEN(f) \
  ((((f)[0] | 0x20) >= 'a' && ((f)[0] | 0x20) <= 'z' && (f)[1] == ':') ? 2 : 0)
#define IS_ABSOLUTE_FILE_NAME(f) (ISSLASH ((f)[FILE_SYSTEM_PREFIX_LEN (f)]))
#define IS_RELATIVE_FILE_NAME(f) (! IS_ABSOLUTE_FILE_NAME (f))
