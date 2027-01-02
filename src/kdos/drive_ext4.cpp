/* kdos: Linux file systems (ext2, ext3, ext4) as DOS drives, on lwext4
   (third_party/lwext4). vmdos's own: not from DOSBox-X, though the drive
   follows DOSBox-X's localDrive (drive_local.cpp, a host folder as a
   drive), which kdos leaves out: DOSBox-X's directory cache
   (drive_cache.cpp) gives each long, case-sensitive Linux name its 8.3
   name, as for a host folder.

   The monitor finds the file systems (kh_lx_scan, kdos_host.c): any
   partition of any of vmdos's disks that holds one, whatever its type,
   or a disk that is one with no partition table. At boot they get drive
   letters after the CD drives (ext4=ro, the default: read-only; ext4=rw:
   writable; ext4=off: none), and EXT4 on Z: lists them and puts them in a
   drive or takes them out. E2FSCK, MKE2FS and RESIZE2F (C:\VMDOS\EXT4,
   third_party/e2fsprogs) can't write to one while it is in a drive.

   Read-write: lwext4's journal, as Linux's (ext3/ext4); each DOS call
   that changes the file system is one transaction, written to the disk
   when the call ends (no write-back cache), so a power-off loses at most
   the call under way, and Linux replays the journal at its next mount. A
   journal Linux left to replay (it wasn't shut down cleanly) is replayed
   when the drive goes in read-write; read-only, such a file system is
   refused (its files may be half-written).

   Names: Linux's are UTF-8; DOS's here are code page 437. A character 437
   has is shown as itself; any other, and any a DOS long name can't have
   (\ : * ? " < > | and control characters), as {U+XXXX}, the escape this
   DOS kernel uses for such names (dos_utf8names.cpp), and a byte that
   isn't UTF-8 as {U+DCxx}: every file can be named, and the names go back
   to Linux's unchanged. Dot files are hidden (DIR /A shows them); a file
   with no write permission for its owner is read-only. Symbolic links are
   followed, an absolute one from the file system's root. Devices, FIFOs
   and sockets are left out. New files and directories get the owner of
   the directory they are made in, modes 644 and 755.

   Times: Linux keeps UTC. DOS's clock is the PC's clock (the RTC), taken
   as UTC unless ext4tz= on the kernel command line says by how much it is
   ahead of UTC (ext4tz=-0500: five hours behind; ext4tz=+0100). */
#include <cstring>
#include <cstdio>
#include <ctime>
#include <sys/stat.h>
#include <string>
#include <vector>
#include "dosbox.h"
#include "dos_inc.h"
#include "drives.h"
#include "support.h"
#include "programs.h"
#include "cross.h"

#include <ext4.h>
#include <ext4_inode.h>
#include <ext4_super.h>

extern "C" {
int kh_lx_scan(void);
int kh_lx_get(int i, int *dev, int *num, uint64_t *start, uint64_t *size, char *label, char *disk, int disk_n);
uint32_t kh_lx_gen(int dev);
int kh_lx_rw(int dev, uint32_t gen, uint64_t lba, uint32_t n, void *buf, int write);
void kh_lx_mounted(int dev, uint64_t start, uint64_t size, int letter, int rw);
int kh_lx_in_drive(int dev, uint64_t start);
void kh_log(const char *s);
const char *kh_cmdline(void);
}
extern int lfn_filefind_handle;

/* ---------------- names: Linux's UTF-8 <-> code page 437 ---------------- */
static const uint16_t cp437[128] = {
    0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
    0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
    0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
    0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0 };

static int to437(uint32_t cp)                     /* -1: 437 hasn't it (NBSP, 0xFF, is left out: DOS takes it for a space) */
{
    for (int i = 0; i < 127; i++) if (cp437[i] == cp) return 0x80 + i;
    return -1;
}
static bool dos_bad(uint32_t c) { return c < 0x20 || c == 0x7F || strchr("\\:*?\"<>|", (int)c) != nullptr; }

/* one Linux name (no '/') to its DOS form */
static std::string name_to_dos(const char *s, size_t n)
{
    std::string out;
    char esc[16];
    for (size_t i = 0; i < n;) {
        uint8_t c = (uint8_t)s[i];
        uint32_t cp; size_t len;
        if (c < 0x80) { cp = c; len = 1; }
        else if (c >= 0xC2 && c <= 0xDF && i + 1 < n && (s[i+1] & 0xC0) == 0x80) { cp = (c & 0x1Fu) << 6 | (s[i+1] & 0x3F); len = 2; }
        else if (c >= 0xE0 && c <= 0xEF && i + 2 < n && (s[i+1] & 0xC0) == 0x80 && (s[i+2] & 0xC0) == 0x80) {
            cp = (c & 0x0Fu) << 12 | (s[i+1] & 0x3Fu) << 6 | (s[i+2] & 0x3F); len = 3;
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) { cp = 0xDC00 + c; len = 1; }
        } else if (c >= 0xF0 && c <= 0xF4 && i + 3 < n && (s[i+1] & 0xC0) == 0x80 && (s[i+2] & 0xC0) == 0x80 && (s[i+3] & 0xC0) == 0x80) {
            cp = (c & 0x07u) << 18 | (s[i+1] & 0x3Fu) << 12 | (s[i+2] & 0x3Fu) << 6 | (s[i+3] & 0x3F); len = 4;
            if (cp < 0x10000 || cp > 0x10FFFF) { cp = 0xDC00 + c; len = 1; }
        } else { cp = 0xDC00 + c; len = 1; }                       /* not UTF-8: the byte, escaped */
        i += len;
        int d;
        if (cp == '{' && i + 1 < n && (s[i] == 'U' || s[i] == 'u') && s[i+1] == '+') out += "{U+007B}";
        else if (cp < 0x80 && !dos_bad(cp)) out += (char)cp;
        else if (cp >= 0x80 && (cp < 0xDC80 || cp > 0xDCFF) && (d = to437(cp)) >= 0) out += (char)d;
        else { snprintf(esc, sizeof esc, cp > 0xFFFF ? "{U+%05X}" : "{U+%04X}", (unsigned)cp); out += esc; }
    }
    return out;
}

static void put_utf8(std::string &o, uint32_t cp)
{
    if (cp >= 0xDC80 && cp <= 0xDCFF) { o += (char)(cp - 0xDC00); return; }   /* a raw byte */
    if (cp < 0x80) o += (char)cp;
    else if (cp < 0x800) { o += (char)(0xC0 | cp >> 6); o += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { o += (char)(0xE0 | cp >> 12); o += (char)(0x80 | (cp >> 6 & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
    else { o += (char)(0xF0 | cp >> 18); o += (char)(0x80 | (cp >> 12 & 0x3F)); o += (char)(0x80 | (cp >> 6 & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
}

/* a path in DOS form (the directory cache's names, '/' between them) to Linux's */
static std::string path_to_linux(const char *s)
{
    std::string o;
    while (*s) {
        uint8_t c = (uint8_t)*s;
        if (c == '{' && (s[1] == 'U' || s[1] == 'u') && s[2] == '+') {
            uint32_t cp = 0; int k = 3;
            while (k < 9 && isxdigit((uint8_t)s[k])) { cp = cp << 4 | (uint32_t)(isdigit((uint8_t)s[k]) ? s[k] - '0' : (toupper((uint8_t)s[k]) - 'A' + 10)); k++; }
            if (k >= 7 && s[k] == '}' && cp <= 0x10FFFF) { put_utf8(o, cp); s += k + 1; continue; }
        }
        if (c < 0x80) o += (char)c; else put_utf8(o, cp437[c - 0x80]);
        s++;
    }
    return o;
}

/* ---------------- times ---------------- */
static long tz_sec;                               /* how far DOS's clock is ahead of UTC */
static void tz_init(void)
{
    const char *c = kh_cmdline(), *p = c ? strstr(c, "ext4tz=") : nullptr;
    tz_sec = 0;
    if (!p) return;
    p += 7;
    int sign = 1;
    if (*p == '-') { sign = -1; p++; } else if (*p == '+') p++;
    int v = 0, nd = 0;
    while (isdigit((uint8_t)*p) && nd < 4) { v = v * 10 + (*p++ - '0'); nd++; }
    tz_sec = sign * (nd > 2 ? (v / 100 * 3600L + v % 100 * 60L) : v * 3600L);
}
static uint32_t now_utc(void) { return (uint32_t)(time(nullptr) - tz_sec); }
static void to_dos_time(uint32_t t, uint16_t *date, uint16_t *tm)
{
    time_t l = (time_t)t + tz_sec;
    struct tm x;
    gmtime_r(&l, &x);
    if (x.tm_year < 80) { *date = DOS_PackDate(1980, 1, 1); *tm = 0; return; }
    if (x.tm_year > 207) { *date = DOS_PackDate(2107, 12, 31); *tm = DOS_PackTime(23, 59, 58); return; }
    *date = DOS_PackDate((uint16_t)(x.tm_year + 1900), (uint16_t)(x.tm_mon + 1), (uint16_t)x.tm_mday);
    *tm = DOS_PackTime((uint16_t)x.tm_hour, (uint16_t)x.tm_min, (uint16_t)x.tm_sec);
}
static uint32_t from_dos_time(uint16_t date, uint16_t tm)
{
    struct tm x = {};
    x.tm_year = (date >> 9) + 80; x.tm_mon = ((date >> 5) & 15) - 1; x.tm_mday = date & 31;
    x.tm_hour = tm >> 11; x.tm_min = (tm >> 5) & 63; x.tm_sec = (tm & 31) * 2;
    if (x.tm_mon < 0) x.tm_mon = 0;
    if (!x.tm_mday) x.tm_mday = 1;
    return (uint32_t)(mktime(&x) - tz_sec);
}

/* ---------------- lwext4's block devices: vmdos's disks ---------------- */
#define LX_DEVS CONFIG_EXT4_BLOCKDEVS_COUNT
struct LxDev {
    ext4_blockdev bd;
    ext4_blockdev_iface ifc;
    uint8_t ph[512];
    int dev; uint32_t gen;
    char name[8];
};
static LxDev *lx_used[LX_DEVS];

static int lx_open(ext4_blockdev *) { return EOK; }
static int lx_close(ext4_blockdev *) { return EOK; }
static int lx_bread(ext4_blockdev *b, void *buf, uint64_t blk, uint32_t n)
{
    LxDev *x = (LxDev *)b->bdif->p_user;
    return kh_lx_rw(x->dev, x->gen, blk, n, buf, 0) ? EIO : EOK;
}
static int lx_bwrite(ext4_blockdev *b, const void *buf, uint64_t blk, uint32_t n)
{
    LxDev *x = (LxDev *)b->bdif->p_user;
    return kh_lx_rw(x->dev, x->gen, blk, n, (void *)buf, 1) ? EIO : EOK;
}

/* ---------------- the drive ---------------- */
class ext4File;
struct Ext4Stat { uint32_t mode, mtime; uint64_t size; uint32_t ino; };

class ext4Drive : public DOS_Drive {
public:
    ext4Drive(char letter_, int dev, uint64_t start, uint64_t size, bool rw, std::string &err);
    ~ext4Drive();
    bool ok = false, journal = false, jstopped = false;
    int lx_dev; uint64_t lx_start, lx_size; char letter;
    std::vector<ext4File *> open_files;

    bool FileOpen(DOS_File **file, const char *name, uint32_t flags) override;
    bool FileCreate(DOS_File **file, const char *name, uint16_t attributes) override;
    bool FileUnlink(const char *name) override;
    bool RemoveDir(const char *dir) override;
    bool MakeDir(const char *dir) override;
    bool TestDir(const char *dir) override;
    bool FindFirst(const char *_dir, DOS_DTA &dta, bool fcb_findfirst = false) override;
    bool FindNext(DOS_DTA &dta) override;
    bool SetFileAttr(const char *name, uint16_t attr) override;
    bool GetFileAttr(const char *name, uint16_t *attr) override;
    bool GetFileAttrEx(char *name, struct stat *status) override;
    unsigned long GetCompressedSize(char *name) override;
    bool Rename(const char *oldname, const char *newname) override;
    bool AllocationInfo(uint16_t *b, uint8_t *s, uint16_t *t, uint16_t *f) override;
    bool AllocationInfo32(uint32_t *b, uint32_t *s, uint32_t *t, uint32_t *f) override;
    bool AllocationInfo64(uint32_t *b, uint32_t *s, uint64_t *t, uint64_t *f) override;
    bool FileExists(const char *name) override;
    bool FileStat(const char *name, FileStat_Block *const stat_block) override;
    uint8_t GetMediaByte(void) override { return 0xF8; }
    bool isRemote(void) override { return false; }
    bool isRemovable(void) override { return false; }
    Bits UnMount(void) override { delete this; return 0; }
    char const *GetLabel() override { return dirCache.GetLabel(); }
    void SetLabel(const char *label, bool iscdrom, bool updatable) override { dirCache.SetLabel(label, iscdrom, updatable); }
    void EmptyCache(void) override { dirCache.EmptyCache(); }
    void *opendir(const char *name) override;
    void closedir(void *handle) override;
    bool read_directory_first(void *handle, char *entry_name, char *entry_sname, bool &is_directory) override;
    bool read_directory_next(void *handle, char *entry_name, char *entry_sname, bool &is_directory) override;

    /* a DOS name (relative to the drive's root) as the cache knows it, and as lwext4 path */
    std::string dos_path(const char *name) { char b[CROSS_LEN]; snprintf(b, sizeof b, "%s%s", basedir, name); CROSS_FILENAME(b); return b; }
    std::string lx_path(const char *name, bool expand_last)
    {
        std::string p = dos_path(name);
        char b[CROSS_LEN];
        strncpy(b, p.c_str(), sizeof b - 1); b[sizeof b - 1] = 0;
        if (expand_last) dirCache.ExpandName(b);
        else strcpy(b, dirCache.GetExpandName(b));
        return path_to_linux(b);
    }
    bool resolve(const std::string &in, std::string &out, bool follow_last);
    bool lstat(const std::string &p, Ext4Stat &st);
    bool stat_follow(const std::string &p, Ext4Stat &st) { std::string r; return resolve(p, r, true) && lstat(r, st); }
    uint16_t dos_attr(const Ext4Stat &st, const char *name);
    void new_owner(const std::string &p, uint32_t mode);
    bool busy(uint32_t ino);
    bool err(int r, uint16_t dos_err) { if (r == EROFS) dos_err = DOSERR_WRITE_PROTECTED; DOS_SetError(dos_err); return false; }

    char mp[8];
    ext4_sblock *sb = nullptr;
    LxDev *lx = nullptr;
    DOS_Drive_Cache dirCache;
    char basedir[8];
    std::string srch_dir[MAX_OPENDIRS];
    uint16_t lfn_id[LFN_FILEFIND_MAX];
    std::string lfn_dir[LFN_FILEFIND_MAX];
};

class ext4File : public DOS_File {
public:
    ext4File(ext4Drive *d, const char *dosname, const std::string &p, const ext4_file &f, uint32_t fl)
        : drv(d), path(p), fh(f)
    {
        open = true; flags = fl; attr = DOS_ATTR_ARCHIVE;
        name = nullptr; SetName(dosname);
        drv->open_files.push_back(this);
        UpdateDateTimeFromHost();
    }
    ~ext4File() { if (open) close_now(); }
    bool Read(uint8_t *data, uint16_t *size) override;
    bool Write(const uint8_t *data, uint16_t *size) override;
    bool Seek(uint32_t *p, uint32_t type) override;
    bool Close() override { if (refCtr == 1) close_now(); return true; }
    uint16_t GetInformation(void) override { return 0; }
    bool UpdateDateTimeFromHost(void) override;
    uint32_t GetSeekPos() override { return (uint32_t)pos; }
    void close_now(void);
    bool fill_to(uint64_t at);

    ext4Drive *drv;
    std::string path;
    ext4_file fh;
    uint64_t pos = 0;
    bool written = false;
};

/* ---- paths ---- */
bool ext4Drive::lstat(const std::string &p, Ext4Stat &st)
{
    struct ext4_inode in;
    uint32_t ino;
    if (ext4_raw_inode_fill(p.c_str(), &ino, &in) != EOK) return false;
    st.mode = ext4_inode_get_mode(sb, &in);
    st.size = ext4_inode_get_size(sb, &in);
    st.mtime = ext4_inode_get_modif_time(&in);
    st.ino = ino;
    return true;
}

/* p with its symbolic links followed (the last one too, or not). An
   absolute link is taken from this file system's root. */
bool ext4Drive::resolve(const std::string &in, std::string &out, bool follow_last)
{
    Ext4Stat st;
    std::string root(mp);
    if (in.size() <= root.size()) { out = in; return true; }
    if (lstat(in, st) && ((st.mode & EXT4_INODE_MODE_TYPE_MASK) != EXT4_INODE_MODE_SOFTLINK || !follow_last)) { out = in; return true; }
    /* the slow way: a component at a time */
    std::string done = root, rest = in.substr(root.size());
    int hops = 0;
    while (!rest.empty()) {
        size_t sl = rest.find('/');
        std::string comp = rest.substr(0, sl);
        rest = sl == std::string::npos ? "" : rest.substr(sl + 1);
        if (comp.empty() || comp == ".") continue;
        if (comp == "..") {
            if (done.size() > root.size()) { done.erase(done.size() - 1); done.erase(done.rfind('/') + 1); }
            continue;
        }
        std::string next = done + comp;
        if (!lstat(next, st)) {
            if (!rest.empty()) return false;
            out = next; return true;                                /* the last one need not exist (a new file) */
        }
        if ((st.mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_SOFTLINK && (follow_last || !rest.empty())) {
            if (++hops > 16) return false;
            char t[CROSS_LEN]; size_t n = 0;
            if (ext4_readlink(next.c_str(), t, sizeof t - 1, &n) != EOK || !n) return false;
            t[n] = 0;
            if (t[0] == '/') { done = root; rest = std::string(t + 1) + (rest.empty() ? "" : "/" + rest); }
            else rest = std::string(t) + (rest.empty() ? "" : "/" + rest);
            continue;
        }
        done = next;
        if (!rest.empty()) done += '/';
    }
    if (done.size() > root.size() && done.back() == '/') done.pop_back();
    out = done;
    return true;
}

uint16_t ext4Drive::dos_attr(const Ext4Stat &st, const char *name)
{
    uint16_t a = (st.mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_DIRECTORY ? DOS_ATTR_DIRECTORY : DOS_ATTR_ARCHIVE;
    if (!(st.mode & 0200) && !(a & DOS_ATTR_DIRECTORY)) a |= DOS_ATTR_READ_ONLY;
    const char *b = strrchr(name, '/');
    b = b ? b + 1 : name;
    if (b[0] == '.' && strcmp(b, ".") && strcmp(b, "..")) a |= DOS_ATTR_HIDDEN;
    return a;
}

/* a new file or directory: its parent's owner, the mode, the times now */
void ext4Drive::new_owner(const std::string &p, uint32_t mode)
{
    std::string parent = p.substr(0, p.rfind('/') + 1);
    uint32_t uid = 0, gid = 0, t = now_utc();
    if (ext4_owner_get(parent.c_str(), &uid, &gid) == EOK) ext4_owner_set(p.c_str(), uid, gid);
    uint32_t m;
    if (ext4_mode_get(p.c_str(), &m) == EOK) ext4_mode_set(p.c_str(), (m & EXT4_INODE_MODE_TYPE_MASK) | mode);
    ext4_atime_set(p.c_str(), t); ext4_mtime_set(p.c_str(), t); ext4_ctime_set(p.c_str(), t); ext4_crtime_set(p.c_str(), t);
}

bool ext4Drive::busy(uint32_t ino)
{
    for (auto *f : open_files) if (f->open && f->fh.inode == ino) return true;
    return false;
}

/* ---- mounting ---- */
ext4Drive::ext4Drive(char letter_, int dev, uint64_t start, uint64_t size, bool rw, std::string &err)
{
    lx_dev = dev; lx_start = start; lx_size = size; letter = letter_;
    snprintf(mp, sizeof mp, "/%c/", letter_);
    strcpy(basedir, mp);
    int slot = 0;
    while (slot < LX_DEVS && lx_used[slot]) slot++;
    if (slot == LX_DEVS) { err = "too many Linux drives"; return; }
    lx = new LxDev();
    lx->dev = dev; lx->gen = kh_lx_gen(dev);
    snprintf(lx->name, sizeof lx->name, "lx%d", slot);
    lx->ifc.open = lx_open; lx->ifc.bread = lx_bread; lx->ifc.bwrite = lx_bwrite; lx->ifc.close = lx_close;
    lx->ifc.ph_bsize = 512; lx->ifc.ph_bcnt = start + size; lx->ifc.ph_bbuf = lx->ph; lx->ifc.p_user = lx;
    lx->bd.bdif = &lx->ifc;
    lx->bd.part_offset = start * 512; lx->bd.part_size = size * 512;
    if (ext4_device_register(&lx->bd, lx->name) != EOK) { err = "lwext4 has no room for another disk"; delete lx; lx = nullptr; return; }
    lx_used[slot] = lx;

    /* read-only first, to see what it is before writing anything */
    int r = ext4_mount(lx->name, mp, true);
    if (r != EOK) {
        err = r == ENOTSUP ? "it uses ext4 features lwext4 doesn't have (inline data, encryption, casefold, large_dir, bigalloc?)" : "not a file system lwext4 can read";
        return;
    }
    ext4_get_sblock(mp, &sb);
    uint32_t inc = ext4_get32(sb, features_incompatible), roc = ext4_get32(sb, features_read_only);
    journal = ext4_sb_feature_com(sb, EXT4_FCOM_HAS_JOURNAL);
    bool recover = journal && (inc & EXT4_FINCOM_RECOVER);
    if (rw && (roc & ~CONFIG_SUPPORTED_FRO_COM)) { rw = false; err = "read-only: it uses features lwext4 can't write"; }
    if (rw && (ext4_get16(sb, state) & EXT4_SUPERBLOCK_STATE_ERROR_FS)) { rw = false; err = "read-only: Linux found errors in it (run fsck)"; }
    if (!rw && recover) {
        ext4_umount(mp); sb = nullptr;
        err = "Linux didn't shut down cleanly (its journal needs replaying): EXT4 d: n /RW replays it, or boot Linux";
        return;
    }
    if (rw) {
        ext4_umount(mp); sb = nullptr;
        if ((r = ext4_mount(lx->name, mp, false)) != EOK) { err = "can't mount it read-write"; return; }
        ext4_get_sblock(mp, &sb);
        if (journal) {
            if ((r = ext4_recover(mp)) != EOK) { ext4_umount(mp); sb = nullptr; err = "its journal can't be replayed"; return; }
            if ((r = ext4_journal_start(mp)) != EOK) { ext4_umount(mp); sb = nullptr; err = "its journal can't be started"; return; }
        }
    }
    readonly = !rw;
    ok = true;
    kh_lx_mounted(dev, start, size, letter_, rw);                   /* E2FSCK, MKE2FS, INT 13h: hands off */
    for (auto &h : lfn_id) h = 0;
    char label[17] = {};
    memcpy(label, sb->volume_name, 16);
    snprintf(info, sizeof info, "Linux %s, %s", journal ? (ext4_sb_feature_incom(sb, EXT4_FINCOM_EXTENTS) ? "ext4" : "ext3") : "ext2", rw ? "read-write" : "read-only");
    dirCache.SetBaseDir(basedir, this);
    if (label[0]) dirCache.SetLabel(name_to_dos(label, strlen(label)).c_str(), false, false);
}

ext4Drive::~ext4Drive()
{
    for (auto *f : open_files) if (f->open) f->close_now();
    if (sb) {
        if (!readonly && journal && !jstopped) ext4_journal_stop(mp);
        ext4_umount(mp);
    }
    if (ok) kh_lx_mounted(lx_dev, lx_start, lx_size, 0, 0);
    if (lx) {
        ext4_device_unregister(lx->name);
        for (auto &u : lx_used) if (u == lx) u = nullptr;
        delete lx;
    }
}

/* ---- the directory cache's view of the disk ---- */
struct Ext4Dir { ext4_dir d; std::string path; bool root; };

void *ext4Drive::opendir(const char *name)
{
    std::string p = path_to_linux(name), r;
    if (p.size() > 1 && p.back() == '/' && p.size() > strlen(mp)) p.pop_back();
    if (!resolve(p, r, true)) return nullptr;
    if (r.back() != '/') r += '/';
    Ext4Dir *d = new Ext4Dir;
    if (ext4_dir_open(&d->d, r.c_str()) != EOK) { delete d; return nullptr; }
    d->path = r;
    d->root = r == mp;
    return d;
}
void ext4Drive::closedir(void *h) { Ext4Dir *d = (Ext4Dir *)h; ext4_dir_close(&d->d); delete d; }
bool ext4Drive::read_directory_first(void *h, char *entry_name, char *entry_sname, bool &is_directory)
{
    return read_directory_next(h, entry_name, entry_sname, is_directory);
}
bool ext4Drive::read_directory_next(void *h, char *entry_name, char *entry_sname, bool &is_directory)
{
    Ext4Dir *d = (Ext4Dir *)h;
    const ext4_direntry *e;
    while ((e = ext4_dir_entry_next(&d->d))) {
        if (!e->inode || !e->name_length) continue;
        std::string ln((const char *)e->name, e->name_length);
        if (ln == "." || ln == "..") { if (d->root) continue; }
        int t = e->inode_type;
        if (t == EXT4_DE_DIR) is_directory = true;
        else if (t == EXT4_DE_REG_FILE) is_directory = false;
        else if (t == EXT4_DE_SYMLINK || t == EXT4_DE_UNKNOWN) {
            Ext4Stat st;
            if (!stat_follow(d->path + ln, st)) continue;           /* a dangling link */
            uint32_t ty = st.mode & EXT4_INODE_MODE_TYPE_MASK;
            if (ty == EXT4_INODE_MODE_DIRECTORY) is_directory = true;
            else if (ty == EXT4_INODE_MODE_FILE) is_directory = false;
            else continue;
        } else continue;                                            /* devices, FIFOs, sockets */
        std::string dn = name_to_dos(ln.data(), ln.size());
        if (dn.size() >= CROSS_LEN || dn.size() > LFN_NAMELENGTH) continue;
        strcpy(entry_name, dn.c_str());
        entry_sname[0] = 0;
        if (ln == "." || ln == "..") strcpy(entry_sname, ln.c_str());
        return true;
    }
    return false;
}

/* ---- files ---- */
bool ext4Drive::FileOpen(DOS_File **file, const char *name, uint32_t flags)
{
    bool wr = (flags & 0xf) == OPEN_WRITE || (flags & 0xf) == OPEN_READWRITE;
    if ((flags & 0xf) > OPEN_READ_NO_MOD || (flags & 0xf) == 3) { DOS_SetError(DOSERR_ACCESS_CODE_INVALID); return false; }
    if (wr && readonly) { DOS_SetError(DOSERR_WRITE_PROTECTED); return false; }
    std::string p;
    Ext4Stat st;
    if (!resolve(lx_path(name, true), p, true) || !lstat(p, st)) { DOS_SetError(DOSERR_FILE_NOT_FOUND); return false; }
    if ((st.mode & EXT4_INODE_MODE_TYPE_MASK) != EXT4_INODE_MODE_FILE) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    ext4_file f;
    if (ext4_fopen(&f, p.c_str(), wr ? "r+b" : "rb") != EOK) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    *file = new ext4File(this, name, p, f, flags);
    return true;
}

bool ext4Drive::FileCreate(DOS_File **file, const char *name, uint16_t attributes)
{
    if (readonly) { DOS_SetError(DOSERR_WRITE_PROTECTED); return false; }
    if (attributes & DOS_ATTR_VOLUME) return true;                  /* the label is Linux's (e2label) */
    std::string p;
    Ext4Stat st;
    if (!resolve(lx_path(name, false), p, true)) { DOS_SetError(DOSERR_PATH_NOT_FOUND); return false; }
    bool existed = lstat(p, st);
    if (existed && (st.mode & EXT4_INODE_MODE_TYPE_MASK) != EXT4_INODE_MODE_FILE) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    std::string parent = p.substr(0, p.rfind('/') + 1);
    Ext4Stat pst;
    if (!lstat(parent, pst) || (pst.mode & EXT4_INODE_MODE_TYPE_MASK) != EXT4_INODE_MODE_DIRECTORY) { DOS_SetError(DOSERR_PATH_NOT_FOUND); return false; }
    ext4_file f;
    int r = ext4_fopen(&f, p.c_str(), "w+b");
    if (r != EOK) return err(r, DOSERR_ACCESS_DENIED);
    if (!existed) {
        new_owner(p, 0644);
        if (attributes & DOS_ATTR_READ_ONLY) ext4_mode_set(p.c_str(), EXT4_INODE_MODE_FILE | 0444);
        dirCache.AddEntry(dos_path(name).c_str(), true);
    }
    ext4File *e = new ext4File(this, name, p, f, OPEN_READWRITE);
    e->written = true;
    *file = e;
    return true;
}

bool ext4Drive::FileUnlink(const char *name)
{
    if (readonly) { DOS_SetError(DOSERR_WRITE_PROTECTED); return false; }
    std::string p;
    Ext4Stat st;
    if (!resolve(lx_path(name, false), p, false) || !lstat(p, st)) { DOS_SetError(DOSERR_FILE_NOT_FOUND); return false; }
    if ((st.mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_DIRECTORY) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    if (busy(st.ino)) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }   /* lwext4 would free an open file's blocks */
    int r = ext4_fremove(p.c_str());
    if (r != EOK) return err(r, DOSERR_ACCESS_DENIED);
    dirCache.DeleteEntry(dos_path(name).c_str());
    return true;
}

bool ext4Drive::MakeDir(const char *dir)
{
    if (readonly) { DOS_SetError(DOSERR_WRITE_PROTECTED); return false; }
    std::string p;
    Ext4Stat st;
    if (!resolve(lx_path(dir, false), p, false)) { DOS_SetError(DOSERR_PATH_NOT_FOUND); return false; }
    if (lstat(p, st)) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    int r = ext4_dir_mk(p.c_str());
    if (r != EOK) return err(r, DOSERR_ACCESS_DENIED);
    new_owner(p, 0755);
    dirCache.CacheOut(dos_path(dir).c_str(), true);
    return true;
}

bool ext4Drive::RemoveDir(const char *dir)
{
    if (readonly) { DOS_SetError(DOSERR_WRITE_PROTECTED); return false; }
    std::string p;
    Ext4Stat st;
    if (!resolve(lx_path(dir, false), p, false) || !lstat(p, st)) { DOS_SetError(DOSERR_PATH_NOT_FOUND); return false; }
    if ((st.mode & EXT4_INODE_MODE_TYPE_MASK) != EXT4_INODE_MODE_DIRECTORY || p.size() <= strlen(mp)) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    /* lwext4's ext4_dir_rm takes everything in it: DOS's RD only an empty one */
    ext4_dir d;
    if (ext4_dir_open(&d, (p + "/").c_str()) != EOK) { DOS_SetError(DOSERR_PATH_NOT_FOUND); return false; }
    const ext4_direntry *e;
    bool empty = true;
    while ((e = ext4_dir_entry_next(&d)))
        if (e->inode && !(e->name_length == 1 && e->name[0] == '.') && !(e->name_length == 2 && e->name[0] == '.' && e->name[1] == '.')) { empty = false; break; }
    ext4_dir_close(&d);
    if (!empty) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    int r = ext4_dir_rm(p.c_str());
    if (r != EOK) return err(r, DOSERR_ACCESS_DENIED);
    dirCache.DeleteEntry(dos_path(dir).c_str(), true);
    return true;
}

bool ext4Drive::TestDir(const char *dir)
{
    if (!*dir) return true;
    Ext4Stat st;
    return stat_follow(lx_path(dir, true), st) && (st.mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_DIRECTORY;
}

bool ext4Drive::Rename(const char *oldname, const char *newname)
{
    if (readonly) { DOS_SetError(DOSERR_WRITE_PROTECTED); return false; }
    std::string o, n;
    Ext4Stat st;
    if (!resolve(lx_path(oldname, true), o, false) || !lstat(o, st)) { DOS_SetError(DOSERR_FILE_NOT_FOUND); return false; }
    if (!resolve(lx_path(newname, false), n, false)) { DOS_SetError(DOSERR_PATH_NOT_FOUND); return false; }
    Ext4Stat nst;
    if (lstat(n, nst)) {
        if (nst.ino != st.ino) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }   /* DOS doesn't replace a file */
        if (o == n) return true;
    }
    int r = ext4_frename(o.c_str(), n.c_str());
    if (r != EOK) return err(r, DOSERR_ACCESS_DENIED);
    for (auto *f : open_files) if (f->path == o) f->path = n;
    dirCache.CacheOut(dos_path(oldname).c_str());
    dirCache.CacheOut(dos_path(newname).c_str());
    return true;
}

/* ---- attributes ---- */
bool ext4Drive::GetFileAttr(const char *name, uint16_t *attr)
{
    Ext4Stat st;
    std::string p = lx_path(name, true);
    if (!stat_follow(p, st)) { *attr = 0; DOS_SetError(DOSERR_FILE_NOT_FOUND); return false; }
    *attr = dos_attr(st, p.c_str());
    return true;
}
bool ext4Drive::SetFileAttr(const char *name, uint16_t attr)
{
    std::string p;
    Ext4Stat st;
    if (!resolve(lx_path(name, true), p, true) || !lstat(p, st)) { DOS_SetError(DOSERR_FILE_NOT_FOUND); return false; }
    if ((st.mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_DIRECTORY) return true;
    bool ro = !(st.mode & 0200);
    if (ro == !!(attr & DOS_ATTR_READ_ONLY)) return true;           /* hidden, system, archive: Linux has none */
    if (readonly) { DOS_SetError(DOSERR_WRITE_PROTECTED); return false; }
    uint32_t m = st.mode & 07777;
    m = (attr & DOS_ATTR_READ_ONLY) ? m & ~0222u : m | 0200 | (m & 0040 ? 0020 : 0) | (m & 0004 && (m & 0002) ? 0002 : 0);
    int r = ext4_mode_set(p.c_str(), (st.mode & EXT4_INODE_MODE_TYPE_MASK) | m);
    if (r != EOK) return err(r, DOSERR_ACCESS_DENIED);
    ext4_ctime_set(p.c_str(), now_utc());
    return true;
}
bool ext4Drive::GetFileAttrEx(char *name, struct stat *status)
{
    Ext4Stat st;
    if (!stat_follow(lx_path(name, true), st)) return false;
    memset(status, 0, sizeof *status);
    status->st_mode = (st.mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_DIRECTORY ? S_IFDIR | 0755 : S_IFREG | (st.mode & 0777);
    status->st_size = (off_t)st.size;
    status->st_mtime = (time_t)st.mtime + tz_sec;
    return true;
}
unsigned long ext4Drive::GetCompressedSize(char *name)
{
    Ext4Stat st;
    return stat_follow(lx_path(name, true), st) ? (unsigned long)st.size : 0;
}
bool ext4Drive::FileExists(const char *name)
{
    Ext4Stat st;
    return stat_follow(lx_path(name, true), st) && (st.mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_FILE;
}
bool ext4Drive::FileStat(const char *name, FileStat_Block *const b)
{
    Ext4Stat st;
    std::string p = lx_path(name, true);
    if (!stat_follow(p, st)) return false;
    to_dos_time(st.mtime, &b->date, &b->time);
    b->size = (uint32_t)st.size;
    b->attr = dos_attr(st, p.c_str());
    return true;
}

/* ---- free space ---- */
bool ext4Drive::AllocationInfo64(uint32_t *b, uint32_t *s, uint64_t *t, uint64_t *f)
{
    ext4_mount_stats ms;
    if (ext4_mount_point_stats(mp, &ms) != EOK) return false;
    *b = 512; *s = ms.block_size / 512; *t = ms.blocks_count; *f = ms.free_blocks_count;
    return true;
}
bool ext4Drive::AllocationInfo32(uint32_t *b, uint32_t *s, uint32_t *t, uint32_t *f)
{
    uint64_t t64, f64;
    if (!AllocationInfo64(b, s, &t64, &f64)) return false;
    *t = t64 > 0xFFFFFFF0ull ? 0xFFFFFFF0u : (uint32_t)t64;
    *f = f64 > 0xFFFFFFF0ull ? 0xFFFFFFF0u : (uint32_t)f64;
    return true;
}
bool DOS_CommonFAT32FAT16DiskSpaceConv(uint16_t *, uint8_t *, uint16_t *, uint16_t *, const uint32_t, const uint32_t, const uint32_t, const uint32_t);
bool ext4Drive::AllocationInfo(uint16_t *b, uint8_t *s, uint16_t *t, uint16_t *f)
{
    uint32_t b32, s32, t32, f32;
    return AllocationInfo32(&b32, &s32, &t32, &f32) && DOS_CommonFAT32FAT16DiskSpaceConv(b, s, t, f, b32, s32, t32, f32);
}

/* ---- searches (as localDrive's) ---- */
bool ext4Drive::FindFirst(const char *_dir, DOS_DTA &dta, bool fcb_findfirst)
{
    char tempDir[CROSS_LEN];
    snprintf(tempDir, sizeof tempDir, "%s%s", basedir, _dir);
    CROSS_FILENAME(tempDir);
    size_t len = strlen(tempDir);
    for (size_t i = 0; i < len; i++) tempDir[i] = (char)toupper((uint8_t)tempDir[i]);
    if (len && tempDir[len - 1] != CROSS_FILESPLIT) strcat(tempDir, "/");
    uint16_t id;
    if (!dirCache.FindFirst(tempDir, id)) { DOS_SetError(DOSERR_PATH_NOT_FOUND); return false; }
    if (lfn_filefind_handle >= LFN_FILEFIND_MAX) { dta.SetDirID(id); srch_dir[id] = tempDir; }
    else { lfn_id[lfn_filefind_handle] = id; lfn_dir[lfn_filefind_handle] = tempDir; }
    uint8_t sAttr;
    dta.GetSearchParams(sAttr, tempDir, false);
    if (sAttr == DOS_ATTR_VOLUME) {
        if (!*dirCache.GetLabel()) { DOS_SetError(DOSERR_NO_MORE_FILES); return false; }
        dta.SetResult(dirCache.GetLabel(), dirCache.GetLabel(), 0, 0, 0, 0, DOS_ATTR_VOLUME);
        return true;
    } else if ((sAttr & DOS_ATTR_VOLUME) && *_dir == 0 && !fcb_findfirst) {
        if (WildFileCmp(dirCache.GetLabel(), tempDir)) {
            dta.SetResult(dirCache.GetLabel(), dirCache.GetLabel(), 0, 0, 0, 0, DOS_ATTR_VOLUME);
            return true;
        }
    }
    return FindNext(dta);
}

bool ext4Drive::FindNext(DOS_DTA &dta)
{
    char *dir_ent, *ldir_ent;
    char full_name[CROSS_LEN], dir_entcopy[CROSS_LEN], ldir_entcopy[CROSS_LEN];
    uint8_t srch_attr; char srch_pattern[LFN_NAMELENGTH + 1];
    dta.GetSearchParams(srch_attr, srch_pattern, false);
    uint16_t id = lfn_filefind_handle >= LFN_FILEFIND_MAX ? dta.GetDirID() : lfn_id[lfn_filefind_handle];
again:
    if (!dirCache.FindNext(id, dir_ent, ldir_ent)) {
        if (lfn_filefind_handle < LFN_FILEFIND_MAX) { lfn_id[lfn_filefind_handle] = 0; lfn_dir[lfn_filefind_handle] = ""; }
        DOS_SetError(DOSERR_NO_MORE_FILES);
        return false;
    }
    if (!WildFileCmp(dir_ent, srch_pattern) && !LWildFileCmp(ldir_ent, srch_pattern)) goto again;
    const std::string &sd = lfn_filefind_handle >= LFN_FILEFIND_MAX ? srch_dir[id] : lfn_dir[lfn_filefind_handle];
    snprintf(full_name, sizeof full_name, "%s%s", sd.empty() ? basedir : sd.c_str(), dir_ent);
    strncpy(dir_entcopy, dir_ent, sizeof dir_entcopy - 1); dir_entcopy[sizeof dir_entcopy - 1] = 0;
    strncpy(ldir_entcopy, ldir_ent, sizeof ldir_entcopy - 1); ldir_entcopy[sizeof ldir_entcopy - 1] = 0;
    std::string p = path_to_linux(dirCache.GetExpandName(full_name));
    Ext4Stat st;
    if (!stat_follow(p, st)) goto again;
    uint32_t ty = st.mode & EXT4_INODE_MODE_TYPE_MASK;
    if (ty != EXT4_INODE_MODE_DIRECTORY && ty != EXT4_INODE_MODE_FILE) goto again;
    /* A link to a directory this search is already in (/usr/bin/X11 -> .,
       link -> /): not listed, or a program that looks through the whole
       drive goes round in it. It can still be used by name. */
    if (ty == EXT4_INODE_MODE_DIRECTORY && strcmp(dir_entcopy, ".") && strcmp(dir_entcopy, "..")) {
        Ext4Stat l;
        if (lstat(p, l) && (l.mode & EXT4_INODE_MODE_TYPE_MASK) == EXT4_INODE_MODE_SOFTLINK) {
            bool loop = false;
            size_t top = strlen(mp);
            for (size_t e = p.rfind('/'); !loop && e != std::string::npos && e + 1 >= top; e = p.rfind('/', e - 1)) {
                Ext4Stat up;
                if (stat_follow(e + 1 <= top ? std::string(mp) : p.substr(0, e), up) && up.ino == st.ino) loop = true;
                if (!e || e + 1 <= top) break;
            }
            if (loop) goto again;
        }
    }
    uint8_t find_attr = (uint8_t)dos_attr(st, ldir_entcopy);
    if (!strcmp(dir_entcopy, ".") || !strcmp(dir_entcopy, "..")) find_attr &= ~DOS_ATTR_HIDDEN;
    if (~srch_attr & (find_attr & (DOS_ATTR_HIDDEN | DOS_ATTR_SYSTEM | DOS_ATTR_DIRECTORY))) goto again;
    char find_name[DOS_NAMELENGTH_ASCII], lfind_name[LFN_NAMELENGTH + 1];
    find_name[0] = 0;
    if (strlen(dir_entcopy) < DOS_NAMELENGTH_ASCII) { strcpy(find_name, dir_entcopy); upcase(find_name); }
    strncpy(lfind_name, ldir_entcopy, LFN_NAMELENGTH); lfind_name[LFN_NAMELENGTH] = 0;
    uint32_t size = 0, hsize = 0;
    if (!(find_attr & DOS_ATTR_DIRECTORY)) { size = (uint32_t)st.size; hsize = (uint32_t)(st.size >> 32); }
    uint16_t d, t;
    to_dos_time(st.mtime, &d, &t);
    dta.SetResult(find_name, lfind_name, size, hsize, d, t, find_attr);
    return true;
}

/* ---- the file ---- */
bool ext4File::UpdateDateTimeFromHost(void)
{
    uint32_t m;
    if (ext4_mtime_get(path.c_str(), &m) != EOK) { time = 0; date = DOS_PackDate(1980, 1, 1); return true; }
    to_dos_time(m, &date, &time);
    return true;
}

bool ext4File::Read(uint8_t *data, uint16_t *size)
{
    if ((flags & 0xf) == OPEN_WRITE) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    uint64_t fs = ext4_fsize(&fh);
    if (pos >= fs) { *size = 0; return true; }
    size_t want = *size, got = 0;
    if (want > fs - pos) want = (size_t)(fs - pos);
    if (ext4_fseek(&fh, (int64_t)pos, SEEK_SET) != EOK || ext4_fread(&fh, data, want, &got) != EOK) {
        *size = 0; DOS_SetError(DOSERR_ACCESS_DENIED); return false;
    }
    pos += got;
    *size = (uint16_t)got;
    return true;
}

/* zeros from the end of the file to at (DOS lets a program seek past the
   end and write there, or set the size there; lwext4 can't seek past it) */
bool ext4File::fill_to(uint64_t at)
{
    static const uint8_t zero[4096] = {};
    uint64_t fs = ext4_fsize(&fh);
    if (ext4_fseek(&fh, (int64_t)fs, SEEK_SET) != EOK) return false;
    while (fs < at) {
        size_t k = at - fs > sizeof zero ? sizeof zero : (size_t)(at - fs), w = 0;
        if (ext4_fwrite(&fh, zero, k, &w) != EOK || w != k) return false;
        fs += w;
    }
    return true;
}

bool ext4File::Write(const uint8_t *data, uint16_t *size)
{
    uint32_t m = flags & 0xf;
    if (m == OPEN_READ || m == OPEN_READ_NO_MOD) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    if (drv->readonly) { DOS_SetError(DOSERR_WRITE_PROTECTED); return false; }
    uint64_t fs = ext4_fsize(&fh);
    written = true;
    if (!*size) {                                                   /* the size is the position now */
        if (pos < fs) return ext4_ftruncate(&fh, pos) == EOK;
        return pos == fs || fill_to(pos);
    }
    if (pos > fs && !fill_to(pos)) { *size = 0; return true; }      /* the disk is full */
    size_t w = 0;
    if (ext4_fseek(&fh, (int64_t)pos, SEEK_SET) != EOK) { *size = 0; DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    int r = ext4_fwrite(&fh, data, *size, &w);
    pos += w;
    *size = (uint16_t)w;                                            /* short: the disk is full */
    if (r != EOK && !w && r != ENOSPC) { DOS_SetError(DOSERR_ACCESS_DENIED); return false; }
    return true;
}

bool ext4File::Seek(uint32_t *p, uint32_t type)
{
    int64_t base;
    switch (type) {
    case DOS_SEEK_SET: base = 0; break;
    case DOS_SEEK_CUR: base = (int64_t)pos; break;
    case DOS_SEEK_END: base = (int64_t)ext4_fsize(&fh); break;
    default: DOS_SetError(DOSERR_FUNCTION_NUMBER_INVALID); return false;
    }
    int64_t n = type == DOS_SEEK_SET ? (int64_t)*p : base + (int32_t)*p;
    if (n < 0) n = (int64_t)ext4_fsize(&fh);                         /* as localDrive (Black Thorne) */
    pos = (uint64_t)n;
    *p = (uint32_t)pos;
    return true;
}

void ext4File::close_now(void)
{
    if (!open) return;
    ext4_fclose(&fh);
    open = false;
    if (!drv->readonly && (written || newtime)) {
        uint32_t t = now_utc();
        ext4_mtime_set(path.c_str(), newtime ? from_dos_time(date, time) : t);
        ext4_ctime_set(path.c_str(), t);
    }
    auto &v = drv->open_files;
    for (size_t i = 0; i < v.size(); i++) if (v[i] == this) { v.erase(v.begin() + (long)i); break; }
}

/* ---------------- the drives, and EXT4 on Z: ---------------- */
static int lx_letter_of(int dev, uint64_t start)
{
    for (int l = 0; l < DOS_DRIVES; l++) {
        ext4Drive *d = Drives[l] ? dynamic_cast<ext4Drive *>(Drives[l]) : nullptr;
        if (d && d->lx_dev == dev && d->lx_start == start) return l;
    }
    return -1;
}

static void size_text(char *b, size_t n, uint64_t sectors)
{
    uint64_t mb = sectors / 2048;
    if (mb >= 10240) snprintf(b, n, "%u GB", (unsigned)(mb / 1024));
    else snprintf(b, n, "%u MB", (unsigned)mb);
}

extern "C" int kdos_cd_letter(int l);          /* cdrom_vmdos.cpp: an empty CD drive has it */

/* file system i of a scan in drive letter l (0 = A:); err: why not */
static bool lx_mount(int i, int l, bool rw, std::string &msg)
{
    int dev, num; uint64_t start, size; char label[17], disk[64];
    int g = kh_lx_get(i, &dev, &num, &start, &size, label, disk, sizeof disk);
    if (g < 0) { msg = "no such Linux file system"; return false; }
    if (g > 0) { msg = "it has no file system yet (mkfs.ext4 makes one)"; return false; }
    if (lx_letter_of(dev, start) >= 0) { msg = "it is in a drive already"; return false; }
    if (int v = kh_lx_in_drive(dev, start)) { msg = std::string("VMDOSNET has it in ") + (char)v + ":"; return false; }
    if (Drives[l] || kdos_cd_letter(l)) { msg = "the drive letter is taken"; return false; }
    std::string why;
    ext4Drive *d = new ext4Drive((char)('A' + l), dev, start, size, rw, why);
    if (!d->ok) { msg = why; delete d; return false; }
    Drives[l] = d;
    mem_writeb(Real2Phys(dos.tables.mediaid) + l * 9, 0xF8);
    msg = why;                                                      /* a note (read-only after all) or nothing */
    LOG_MSG("%c: is %s on %s, partition %d%s%s", 'A' + l, d->GetInfo(), disk, num, why.empty() ? "" : ": ", why.c_str());
    return true;
}

/* The PC restarting or turning off, or DOS starting again (kdos_host.c
   kh_ext4_down): the Linux drives' journals stopped, so Linux finds them
   clean. gone (a restart): the drives unmounted, their partitions free again
   (DOS's files on them go with the DOS that had them); else (power-off,
   which can fail) kdos_ext4_resume starts the journals again. */
extern "C" void kdos_ext4_down(int gone)
{
    for (int l = 0; l < DOS_DRIVES; l++) {
        ext4Drive *d = Drives[l] ? dynamic_cast<ext4Drive *>(Drives[l]) : nullptr;
        if (!d) continue;
        if (gone) {
            char b[40];
            snprintf(b, sizeof b, "EXT4: %c: unmounted\n", 'A' + l);
            kh_log(b);
            Drives[l] = nullptr;
            delete d;
        } else if (!d->readonly && d->journal && d->sb && !d->jstopped) {
            ext4_journal_stop(d->mp);
            d->jstopped = true;
        }
    }
}
extern "C" void kdos_ext4_resume(void)
{
    for (int l = 0; l < DOS_DRIVES; l++) {
        ext4Drive *d = Drives[l] ? dynamic_cast<ext4Drive *>(Drives[l]) : nullptr;
        if (d && d->jstopped && ext4_journal_start(d->mp) == EOK) d->jstopped = false;
    }
}

static bool lx_unmount(int l, std::string &msg)
{
    ext4Drive *d = Drives[l] ? dynamic_cast<ext4Drive *>(Drives[l]) : nullptr;
    if (!d) { msg = "not a Linux drive"; return false; }
    for (int f = 0; f < DOS_FILES; f++)
        if (Files[f] && Files[f]->IsOpen() && Files[f]->GetDrive() == l) { msg = "files are open on it"; return false; }
    Drives[l] = nullptr;
    mem_writeb(Real2Phys(dos.tables.mediaid) + l * 9, 0);
    if (DOS_GetDefaultDrive() == l) DOS_SetDrive((uint8_t)(Drives[2] ? 2 : 25));
    delete d;
    return true;
}

static char boot_note[1024];
const char *kdos_ext4_boot_note(void) { return boot_note; }

/* at boot, after the CD drives: ext4=ro (default), ext4=rw, ext4=off */
void kdos_mount_ext4(void)
{
    tz_init();
    const char *c = kh_cmdline(), *o = c ? strstr(c, "ext4=") : nullptr;
    bool rw = false;
    if (o && (o == c || o[-1] == ' ')) {
        if (!strncmp(o + 5, "off", 3)) return;
        rw = !strncmp(o + 5, "rw", 2);
    }
    int n = kh_lx_scan(), at = 0;
    for (int i = 0; i < n; i++) {
        int l = 3;
        while (l < 26 && (Drives[l] || kdos_cd_letter(l))) l++;
        if (l >= 26) break;
        std::string msg;
        int dev, num; uint64_t start, size; char label[17], disk[64];
        if (kh_lx_get(i, &dev, &num, &start, &size, label, disk, sizeof disk)) continue;   /* empty: MKE2FS's */
        bool ok = lx_mount(i, l, rw, msg);
        if (ok) at += snprintf(boot_note + at, sizeof boot_note - (size_t)at, "ECHO %c: is Linux file system %s%s%s (%s%s%s)\r\n",
                               'A' + l, label[0] ? "\"" : "", label[0] ? label : "", label[0] ? "\"" : "",
                               Drives[l]->readonly ? "read-only" : "read-write", msg.empty() ? "" : ": ", msg.c_str());
        else at += snprintf(boot_note + at, sizeof boot_note - (size_t)at, "ECHO Linux file system LX%d (%s) has no drive letter: %s\r\n",
                            i + 1, disk, msg.c_str());
        if (at >= (int)sizeof boot_note) { boot_note[sizeof boot_note - 1] = 0; break; }
    }
}

class EXT4 : public Program {
public:
    void Run(void) override
    {
        std::string a;
        if (cmd->FindExist("/?", false) || cmd->FindExist("-?", false)) { help(); return; }
        bool rw = cmd->FindExist("/RW", true), un = cmd->FindExist("/U", true);
        int n = kh_lx_scan();
        if (!cmd->FindCommand(1, a)) { list(n); return; }
        if (a.size() != 2 || a[1] != ':' || !isalpha((uint8_t)a[0])) { help(); return; }
        int l = toupper((uint8_t)a[0]) - 'A';
        std::string msg;
        if (un) {
            if (lx_unmount(l, msg)) WriteOut("%c: is free again.\n", 'A' + l);
            else WriteOut("%c: %s.\n", 'A' + l, msg.c_str());
            return;
        }
        std::string num;
        if (!cmd->FindCommand(2, num)) { help(); return; }
        const char *nn = num.c_str();
        if ((nn[0] == 'L' || nn[0] == 'l') && (nn[1] == 'X' || nn[1] == 'x')) nn += 2;
        if (atoi(nn) < 1) { help(); return; }
        int i = atoi(nn) - 1;
        if (lx_mount(i, l, rw, msg)) WriteOut("%c: is %s%s%s.\n", 'A' + l, Drives[l]->GetInfo(), msg.empty() ? "" : "\n  ", msg.c_str());
        else WriteOut("LX%d isn't in %c: %s.\n", i + 1, 'A' + l, msg.c_str());
    }
    void help(void)
    {
        WriteOut("Linux file systems (ext2, ext3, ext4) on vmdos's disks as drives.\n\n"
                 "EXT4                 lists them (LX1, LX2 ...), with their drive letters\n"
                 "EXT4 d: LXn [/RW]    puts LXn in drive d: (read-only without /RW)\n"
                 "EXT4 d: /U           takes it out again\n\n"
                 "At boot they go in the free letters after the CD drives: read-only, or\n"
                 "read-write with ext4=rw on the kernel command line (ext4=off: none).\n"
                 "fsck.ext4 LXn checks one, mkfs.ext4 LXn makes one (not while in a drive).\n");
    }
    void list(int n)
    {
        if (!n) { WriteOut("No Linux file system or partition on vmdos's disks.\n"); return; }
        WriteOut("Name  Drive  Size      Label             Disk\n");
        for (int i = 0; i < n; i++) {
            int dev, num; uint64_t start, size; char label[17], disk[64], sz[16], where[16];
            int g = kh_lx_get(i, &dev, &num, &start, &size, label, disk, sizeof disk);
            size_text(sz, sizeof sz, size);
            int l = lx_letter_of(dev, start);
            if (g > 0) strcpy(where, "empty");
            else if (l >= 0) snprintf(where, sizeof where, "%c: %s", 'A' + l, Drives[l]->readonly ? "ro" : "rw");
            else if (int v = kh_lx_in_drive(dev, start)) snprintf(where, sizeof where, "%c: 9P", v);
            else strcpy(where, "-");
            std::string lb = g ? std::string() : name_to_dos(label, strlen(label));
            char part[16], nm[8];
            if (num) snprintf(part, sizeof part, ", part %d", num); else strcpy(part, "");
            snprintf(nm, sizeof nm, "LX%d", i + 1);
            WriteOut("%-5s %-6s %-9s %-17s %s%s\n", nm, where, sz, lb.c_str(), disk, part);
        }
    }
};
void EXT4_ProgramStart(Program **make) { *make = new EXT4; }
