// vfs_frfs.c - unidades FRFS: H: (RAM, fs.c) e C: (disco, fs_disk.c).
// As duas tem a mesma forma, entao usam o mesmo molde (vfs_frfs_tpl.h).
#include "vfs.h"
#include "fs.h"
#include "fs_disk.h"
#include "kmalloc.h"
#include <stdint.h>

static char up_(char c)      { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }
static int  is_sep_(char c)  { return c == '/' || c == '\\'; }

static void put_label(char *dst, const char *s) {
    int i = 0; while (s[i] && i < 11) { dst[i] = s[i]; i++; } dst[i] = 0;
}
static void put_type(char *dst, const char *s) {
    int i = 0; while (s[i] && i < 7) { dst[i] = s[i]; i++; } dst[i] = 0;
}

// ------------------------------------------------------------------ H: (RAM)
static int ram_info(vfs_info_t *o) {
    put_label(o->label, "RAM"); put_type(o->fstype, "RAM");
    uint32_t total = kmalloc_total(), free_ = kmalloc_free();
    if (free_ > total) free_ = total;
    o->total_kb = total / 1024; o->free_kb = free_ / 1024;
    return VFS_OK;
}

#define PFX        vr_
#define T_ENT      fs_entry_t
#define T_FREE     FS_FREE
#define T_FILE     FS_FILE
#define T_DIR      FS_DIR
#define T_MAX      FS_MAX
#define T_NAME     FS_NAME_LEN
#define T_EXT      FS_EXT_LEN
#define T_TABLE()          fs_table()
#define T_CWD()            fs_cwd()
#define T_SETCWD(i)        fs_set_cwd(i)
#define T_CWDPATH(b, n)    fs_cwd_path(b, n)
#define T_MKDIR(n)         fs_mkdir(n)
#define T_WRITE_IN(d, n, e, c, s)  fs_write_in(d, n, e, c, s)
#define T_DELETE(n, e, isdir)      fs_delete(n, e, isdir)
#define T_RENAME(n, e, nn, ne)     fs_rename(n, e, nn, ne)
#define T_SBEGIN(n, e)     fs_stream_begin(n, e)
#define T_SAPPEND(d, l)    fs_stream_append(d, l)
#define T_SEND()           fs_stream_end()
#define T_SABORT()         fs_stream_abort()
#define T_FORMAT()         fs_format()
#define T_READ(idx, out)   do { out = fs_table()[idx].data; } while (0)
#define INFO_FN            ram_info
#define DRIVE_NAME         vfs_drive_ram
#define LETTER             'H'
#define DESC               "memoria RAM"
#include "vfs_frfs_tpl.h"
#undef PFX
#undef T_ENT
#undef T_FREE
#undef T_FILE
#undef T_DIR
#undef T_MAX
#undef T_NAME
#undef T_EXT
#undef T_TABLE
#undef T_CWD
#undef T_SETCWD
#undef T_CWDPATH
#undef T_MKDIR
#undef T_WRITE_IN
#undef T_DELETE
#undef T_RENAME
#undef T_SBEGIN
#undef T_SAPPEND
#undef T_SEND
#undef T_SABORT
#undef T_FORMAT
#undef T_READ
#undef INFO_FN
#undef DRIVE_NAME
#undef LETTER
#undef DESC

// ------------------------------------------------------------------ C: (disco do sistema)
static int disk_info(vfs_info_t *o) {
    put_label(o->label, "SISTEMA"); put_type(o->fstype, "FRFS");
    uint32_t used = 0;
    fsd_entry_t *t = fsd_table();
    for (int i = 1; i < fsd_max(); i++) if (t[i].type == FSD_FILE) used += t[i].num_secs;
    o->total_kb = FSD_DATA_SECTORS / 2;
    o->free_kb  = (FSD_DATA_SECTORS - used) / 2;
    return VFS_OK;
}

#define PFX        vd_
#define T_ENT      fsd_entry_t
#define T_FREE     FSD_FREE
#define T_FILE     FSD_FILE
#define T_DIR      FSD_DIR
#define T_MAX      FSD_MAX
#define T_NAME     FSD_NAME_LEN
#define T_EXT      FSD_EXT_LEN
#define T_TABLE()          fsd_table()
#define T_CWD()            fsd_cwd()
#define T_SETCWD(i)        fsd_set_cwd(i)
#define T_CWDPATH(b, n)    fsd_cwd_path(b, n)
#define T_MKDIR(n)         fsd_mkdir(n)
#define T_WRITE_IN(d, n, e, c, s)  fsd_write_in(d, n, e, c, s)
#define T_DELETE(n, e, isdir)      fsd_delete(n, e, isdir)
#define T_RENAME(n, e, nn, ne)     fsd_rename(n, e, nn, ne)
#define T_SBEGIN(n, e)     fsd_stream_begin(n, e)
#define T_SAPPEND(d, l)    fsd_stream_append(d, l)
#define T_SEND()           fsd_stream_end()
#define T_SABORT()         fsd_stream_abort()
#define T_FORMAT()         fsd_format()
#define T_READ(idx, out)   do { out = fsd_read_idx(idx); } while (0)
#define INFO_FN            disk_info
#define DRIVE_NAME         vfs_drive_disk
#define LETTER             'C'
#define DESC               "disco do sistema"
#include "vfs_frfs_tpl.h"
