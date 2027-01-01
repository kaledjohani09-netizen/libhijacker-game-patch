
/*
 * Bloodborne 1.09 — FPS-unlock payload for PS5 FW 14.23. Version 7.
 * Built with the MODERN sdk-nxg (prospero-clang), same family as
 * NexHEN/elfldr-nxg and this user's BrowserPS5 boot.elf. sdk-nxg ships
 * 14.xx kernel offsets, so 14.23 works here even though fps60 /
 * ps-patch-system / NeoEnabler binaries (13.60-tested, 359KB-7.9MB)
 * neither support 14.23 nor fit the 14.23 elfldr size limit.
 *
 * v7 changes (field fixes from user crash-loop log, 2027-01-01):
 *  - v6 15s audio delay REMOVED: it moved writes into mid-gameplay and
 *    the game crashed right after 128/128 good writes; watcher re-patched
 *    every relaunch = infinite crash loop. v7 applies at game START
 *    (v5 timing, proven stable for hours) instead.
 *  - Crash guard: if the game dies <60s after a successful apply,
 *    auto-patch turns OFF for this boot and the payload exits.
 *  - pid-exit detection debounced (3 misses); sysctl failure = alive.
 *  - PERSISTENT watcher from v6 kept: send ONCE per console boot.
 *
 * v6 changes (field fixes, user report 2027-01-01):
 *  - PERSISTENT watcher: send ONCE per console boot; auto-patches every
 *    launch (v5 exited after one apply, forcing a resend per launch).
 *  - 15s audio-init delay after detection before any write: applying
 *    Lance's table during audio init breaks hit/roll/footstep SFX.
 *  - gates refused -> no retry on that launch (re-arms on next launch).
 *
 * v3 applies the fps60 patcher method (eladharels/ps5-60fps, FW 13.60)
 * adapted to this one-shot payload:
 *  - watcher polls for the game; patch applies when the game STARTS
 *    (transition not-running -> running), not onto a long-running game.
 *  - every address is resolved first; bytes are read before each write
 *    and logged; a line already holding the patch bytes is skipped
 *    (idempotent); any read failure or write failure aborts that table
 *    immediately and is reported (no blind continuing).
 *  - strict gates before ANY write: ELF magic at module base and
 *    param.sfo APP_VER == 01.09 are REQUIRED (v2 only warned).
 *    v2 field result: detection worked and writes landed, then the
 *    game SIGSEGV'd on return — v3's gates + read-before log exist to
 *    pin down which write (if any) is bad on this console.
 *
 * Variants (BB_RES_MODE):
 *   0 = fps-only safe test (Lance table, no preamble/extras/res)
 *   1 = full native (preamble + fps + motion-blur/chromatic off + no-vsync)
 *   2 = full + Kyo 1440p (NeoEnabler xml, PS4-Pro-mode patch; test item)
 *   3 = 1080p two-word (kept from v2)
 *
 * Delivery on 14.23: send ONE elf raw TCP to PS5_IP:9021 (elfldr-nxg).
 * Keep < 120000 bytes, entry == 0x0 (build.sh enforces both).
 * Log: /data/bb-unlock.log + on-screen notifications.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/proc.h>
#include <sys/user.h>
#include <ps5/kernel.h>
#include <ps5/klog.h>

#ifndef BB_RES_MODE
#define BB_RES_MODE 0
#endif
#ifndef BB_RES_W
#define BB_RES_W 0
#endif
#ifndef BB_RES_H
#define BB_RES_H 0
#endif

typedef struct notify_request { char useless1[45]; char message[3075]; } notify_request_t;
extern int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);
static void notify(const char *msg) {
    notify_request_t req; memset(&req, 0, sizeof(req));
    strncpy(req.message, msg, sizeof(req.message) - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}
static FILE *logf;
static void log_line(const char *fmt, ...) {
    char buf[1024]; va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    if (logf) { fputs(buf, logf); fputc('\n', logf); fflush(logf); }
    printf("%s\n", buf);
}

typedef struct { unsigned long off; const unsigned char *data; unsigned long len; } bb_patch_t;
typedef struct { const unsigned char *pat; const unsigned char *wild; unsigned long plen;
                 const unsigned char *val; unsigned long vlen; long off; } bb_mask_t;
#define BB_NO_ASLR_BASE 0x400000ULL

/* ---- app info (sdk-nxg list_processes sample layout for PROSPERO) ---- */
typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char     title_id[10];
    char     unknown2[0x3c];
} app_info_t;
extern int sceKernelGetAppInfo(pid_t pid, app_info_t *info);
extern int sceSystemServiceGetAppIdOfRunningBigApp(void);
extern int sceSystemServiceGetAppTitleId(int app_id, char *title_id);

/* Bloodborne title ids: old daemon list + NeoEnabler XML list. */
static int is_bb_title(const char *tid) {
    static const char *ids[] = {"CUSA00900","CUSA00207","CUSA00208","CUSA00299",
                                "CUSA01363","CUSA03014","CUSA03023","CUSA03173",
                                "CUSA03179"};
    if (!tid) return 0;
    for (unsigned i = 0; i < sizeof(ids)/sizeof(ids[0]); i++)
        if (!strncmp(tid, ids[i], 9)) return 1;
    return 0;
}
static int title_printable(const char *t) {
    if (!t || !t[0]) return 0;
    for (int i = 0; i < 9 && t[i]; i++)
        if (t[i] < 0x20 || t[i] >= 0x7f) return 0;
    return 1;
}

/* ---- param.sfo APP_VER (real layout: magic 0x46535000; u32 key_off @8,
 *      u32 data_off @12, u32 count @16; 16-byte index entries @0x14:
 *      u16 key_rel, u16 fmt, u32 len, u32 maxlen, u32 data_rel) ---- */
static int sfo_app_ver(const char *title_id, char *out, size_t outsz) {
    char path[512];
    static const char *roots[] = {"/user/appmeta", "/system_data/priv/appmeta",
                                  "/mnt/ext0/user/appmeta", "/mnt/ext1/user/appmeta",
                                  "/user/app", "/user/patch"};
    static const char *files[] = {"param.sfo", "sce_sys/param.sfo"};
    int fd = -1;
    for (unsigned r = 0; r < sizeof(roots)/sizeof(roots[0]) && fd < 0; r++)
        for (unsigned f = 0; f < sizeof(files)/sizeof(files[0]); f++) {
            snprintf(path, sizeof(path), "%s/%s/%s", roots[r], title_id, files[f]);
            fd = open(path, O_RDONLY);
            if (fd >= 0) break;
        }
    if (fd < 0) return -1;
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < 0x200 || st.st_size > 1024*1024) { close(fd); return -1; }
    unsigned char *buf = malloc(st.st_size);
    if (!buf) { close(fd); return -1; }
    ssize_t got = read(fd, buf, st.st_size); close(fd);
    if (got < 0x200) { free(buf); return -1; }
    unsigned int magic   = *(unsigned int*)(buf+0x00);
    unsigned int key_off = *(unsigned int*)(buf+0x08);
    unsigned int data_off= *(unsigned int*)(buf+0x0c);
    unsigned int count   = *(unsigned int*)(buf+0x10);
    if (magic != 0x46535000u || count > 512) { free(buf); return -1; }
    for (unsigned i = 0; i < count; i++) {
        unsigned char *e = buf + 20 + i*16;
        if (e + 16 > buf + got) break;
        unsigned short krel = *(unsigned short*)(e+0x00);
        unsigned int vlen   = *(unsigned int*)(e+0x04);
        unsigned int rel    = *(unsigned int*)(e+0x0c) + data_off;
        unsigned int kpos   = key_off + krel;
        if (kpos >= (unsigned)got || rel + vlen > (unsigned)got) continue;
        if (!strncmp((const char*)(buf+kpos), "APP_VER", 8)) {
            size_t c = vlen < outsz-1 ? vlen : outsz-1;
            memcpy(out, buf+rel, c); out[c] = 0;
            free(buf); return 0;
        }
    }
    free(buf); return -1;
}

/* ---- process list via sysctl (fps60 / sdk sample method) ---- */
typedef struct { char *buf; size_t size; } proc_list_t;
static int proc_list_get(proc_list_t *pl) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    if (sysctl(mib, 4, NULL, &pl->size, NULL, 0)) return -1;
    pl->size += pl->size / 4;
    if (!(pl->buf = malloc(pl->size))) return -1;
    if (sysctl(mib, 4, pl->buf, &pl->size, NULL, 0)) { free(pl->buf); pl->buf = NULL; return -1; }
    return 0;
}
static struct kinfo_proc *proc_list_next(proc_list_t *pl, char **cursor) {
    if (!*cursor) *cursor = pl->buf;
    if (*cursor >= pl->buf + pl->size) return NULL;
    struct kinfo_proc *ki = (struct kinfo_proc*)*cursor;
    if (ki->ki_structsize <= 0 || (size_t)ki->ki_structsize > pl->size) return NULL;
    *cursor += ki->ki_structsize;
    return ki;
}

/* Foreground big app: returns 0 and fills id/tid when a game is foreground. */
static int running_big_app(int *app_id, char *tid, size_t len) {
    char buf[32] = {0};
    int id = sceSystemServiceGetAppIdOfRunningBigApp();
    if (id <= 0) return -1;
    *app_id = id;
    tid[0] = 0;
    if (sceSystemServiceGetAppTitleId(id, buf)) return 0;
    buf[sizeof(buf)-1] = 0;
    snprintf(tid, len, "%s", buf);
    return 0;
}

/* ---- module base: SDK helper first, manual dynlib walk as fallback ---- */
typedef struct dynlib_obj_head {
    unsigned long next;
    unsigned long path;
    unsigned long unknown0[2];
    unsigned int  refcount;
    unsigned long handle;
    unsigned long mapbase;
    unsigned long mapsize;
} dynlib_obj_head_t;
#define DYNLIB_PATH    offsetof(dynlib_obj_head_t, path)
#define DYNLIB_MAPBASE offsetof(dynlib_obj_head_t, mapbase)
#define DYNLIB_MAPSIZE offsetof(dynlib_obj_head_t, mapsize)
#define PROC_DYNLIB_LIST 0x3e8

static unsigned long module_base_manual(int pid, const char *elf, unsigned long *out_size, int verbose) {
    unsigned long kproc = kernel_get_proc(pid);
    unsigned long obj = 0;
    if (!kproc) return 0;
    if (kernel_copyout(kproc + PROC_DYNLIB_LIST, &obj, sizeof(obj)) < 0) return 0;
    int n = 0;
    while (obj && n < 64) {
        unsigned long next = 0, pathp = 0, base = 0, sz = 0;
        char path[256] = {0};
        if (kernel_copyout(obj, &next, sizeof(next)) < 0) break;
        if (kernel_copyout(obj + DYNLIB_PATH, &pathp, sizeof(pathp)) == 0 && pathp)
            kernel_copyout(pathp, path, sizeof(path)-1);
        kernel_copyout(obj + DYNLIB_MAPBASE, &base, sizeof(base));
        kernel_copyout(obj + DYNLIB_MAPSIZE, &sz, sizeof(sz));
        if (verbose) log_line("  pid %d module %d: %s base=0x%lx size=0x%lx", pid, n, path, base, sz);
        const char *b = strrchr(path, '/');
        b = b ? b + 1 : path;
        if (base && !strcmp(b, elf)) { if (out_size) *out_size = sz; return base; }
        obj = next; n++;
    }
    return 0;
}
static unsigned long module_base(int pid, const char *elf, unsigned long *out_size, int verbose) {
    unsigned int h = 0;
    if (out_size) *out_size = 0;
    if (kernel_dynlib_handle(pid, elf, &h) == 0) {
        unsigned long b = kernel_dynlib_mapbase_addr(pid, h);
        if (b) {
            unsigned long sz = 0;
            module_base_manual(pid, elf, &sz, verbose); /* size + module log */
            if (out_size) *out_size = sz;
            return b;
        }
    }
    return module_base_manual(pid, elf, out_size, verbose);
}
static int g_diagnosed = 0;
/* Find the Bloodborne process. Returns 1 when pid/base/title are filled. */
static int find_target(int *out_pid, unsigned long *out_base, unsigned long *out_size,
                       char *title_out, size_t title_sz, int verbose) {
    proc_list_t pl;
    struct kinfo_proc *ki;
    char *cur = NULL;
    int big_id = 0;
    char big_tid[32] = "";
    int have_big = (running_big_app(&big_id, big_tid, sizeof(big_tid)) == 0);
    if (!have_big) { big_id = 0; big_tid[0] = 0; }
    if (!title_printable(big_tid)) big_tid[0] = 0;
    if (proc_list_get(&pl)) {
        log_line("sysctl proc list FAILED errno=%d", errno);
        return 0;
    }
    int eboot_pid = -1, eboot_count = 0;
    int cand_pid = -1;
    char cand_title[32] = "";
    int nproc = 0;
    while ((ki = proc_list_next(&pl, &cur))) {
        nproc++;
        char comm[32] = {0};
        strncpy(comm, ki->ki_comm, sizeof(comm)-1);
        app_info_t info; memset(&info, 0, sizeof(info));
        int rc = sceKernelGetAppInfo(ki->ki_pid, &info);
        char tid[16] = {0};
        if (rc == 0 && title_printable(info.title_id)) {
            strncpy(tid, info.title_id, 9); tid[9] = 0;
        }
        int is_eboot = !strcmp(comm, "eboot.bin");
        if (is_eboot) { eboot_pid = ki->ki_pid; eboot_count++; }
        if (!g_diagnosed && (is_eboot || is_bb_title(tid) ||
            strstr(comm, ".bin") || strstr(comm, ".elf") ||
            (have_big && big_id && info.app_id == (uint32_t)big_id))) {
            log_line("proc pid=%d comm=\"%s\" appinfo rc=%d app_id=0x%x title=\"%s\"",
                     (int)ki->ki_pid, comm, rc, info.app_id, tid);
        }
        if (cand_pid < 0) {
            if (rc == 0 && is_bb_title(tid)) {
                cand_pid = ki->ki_pid;
                snprintf(cand_title, sizeof(cand_title), "%s", tid);
            } else if (have_big && big_tid[0] && big_id && rc == 0 &&
                       info.app_id == (uint32_t)big_id) {
                cand_pid = ki->ki_pid;
                snprintf(cand_title, sizeof(cand_title), "%s", big_tid);
            } else if (have_big && big_tid[0] && tid[0] && !strcmp(tid, big_tid)) {
                cand_pid = ki->ki_pid;
                snprintf(cand_title, sizeof(cand_title), "%s", big_tid);
            }
        }
    }
    free(pl.buf);
    if (!g_diagnosed) {
        log_line("scan: %d procs, big_app=%s id=0x%x, eboot_count=%d",
                 nproc, big_tid[0] ? big_tid : "(none)", big_id, eboot_count);
        g_diagnosed = 1;
    }
    if (cand_pid < 0 && have_big && is_bb_title(big_tid) && eboot_count == 1) {
        cand_pid = eboot_pid;
        snprintf(cand_title, sizeof(cand_title), "%s", big_tid);
        log_line("candidate via sole eboot.bin pid=%d (big app %s)", cand_pid, big_tid);
    }
    if (cand_pid < 0 && eboot_count == 1 && !big_tid[0]) {
        /* Last resort: exactly one installed BB title at 01.09. */
        static const char *ids[] = {"CUSA00900","CUSA00207","CUSA00208","CUSA00299",
                                    "CUSA01363","CUSA03014","CUSA03023","CUSA03173","CUSA03179"};
        char ver[16] = {0}; const char *match = NULL; int matches = 0;
        for (unsigned i = 0; i < sizeof(ids)/sizeof(ids[0]); i++) {
            if (sfo_app_ver(ids[i], ver, sizeof(ver)) == 0 && !strncmp(ver, "01.09", 5)) {
                match = ids[i]; matches++;
            }
        }
        if (matches == 1) {
            cand_pid = eboot_pid;
            snprintf(cand_title, sizeof(cand_title), "%s", match);
            log_line("candidate via sole eboot.bin pid=%d + only installed BB %s 01.09",
                     cand_pid, match);
        }
    }
    if (cand_pid < 0) return 0;
    unsigned long sz = 0;
    unsigned long base = module_base(cand_pid, "eboot.bin", &sz, verbose);
    if (!base) {
        log_line("candidate pid=%d title=%s but eboot.bin base not readable yet (still loading?)",
                 cand_pid, cand_title);
        return 0;
    }
    *out_pid = cand_pid; *out_base = base; *out_size = sz;
    snprintf(title_out, title_sz, "%s", cand_title);
    return 1;
}
/* ---- patch tables (from original game_patch.cpp DoPatch_Bloodborne109) ---- */
static const bb_patch_t g_preamble[] = {
    { 0x04d99138, (const unsigned char[]){0x00,0x00,0x00,0x00}, 4 },
    { 0x04d99154, (const unsigned char[]){0x00,0x00,0x00,0x00}, 4 },
    { 0x04d9916e, (const unsigned char[]){0x00,0x00,0x00,0x00}, 4 },
    { 0x023b67b3, (const unsigned char[]){0x49,0xc7,0x46,0x08,0x01,0x01,0x01,0x01}, 8 },
};
static const unsigned g_preamble_count = sizeof(g_preamble)/sizeof(g_preamble[0]);
static const bb_patch_t g_fps_unlock[] = {
    { 0x00fbc40f, (const unsigned char[]){0xeb,0x1d}, 2 },
    { 0x013d2e16, (const unsigned char[]){0xeb,0x19}, 2 },
    { 0x013d2e18, (const unsigned char[]){0x41,0x56}, 2 },
    { 0x013d2e1a, (const unsigned char[]){0x41,0xc7,0x46,0x08,0x00,0x00,0x00,0x3f}, 8 },
    { 0x013d2e22, (const unsigned char[]){0xc4,0xc1,0x7a,0x5e,0x46,0x08}, 6 },
    { 0x013d2e28, (const unsigned char[]){0x41,0x5e}, 2 },
    { 0x013d2e2a, (const unsigned char[]){0xe9,0x33,0x07,0x00,0x00}, 5 },
    { 0x013d2e2f, (const unsigned char[]){0x90}, 1 },
    { 0x013d2e30, (const unsigned char[]){0x90}, 1 },
    { 0x013d3557, (const unsigned char[]){0xc4,0xc1,0x7a,0x10,0x46,0x08}, 6 },
    { 0x013d355d, (const unsigned char[]){0xe9,0xb6,0xf8,0xff,0xff}, 5 },
    { 0x01bf9b71, (const unsigned char[]){0xe9,0x33,0x01,0x00,0x00}, 5 },
    { 0x01bf9b76, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9b77, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9ca9, (const unsigned char[]){0x48,0x8d,0x05,0x48,0x68,0xd4,0x03}, 7 },
    { 0x01bf9cb0, (const unsigned char[]){0x48,0x8b,0x00}, 3 },
    { 0x01bf9cb3, (const unsigned char[]){0x8b,0x80,0x64,0x02,0x00,0x00}, 6 },
    { 0x01bf9cb9, (const unsigned char[]){0x89,0x45,0xb8}, 3 },
    { 0x01bf9cbc, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cbd, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cbe, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cbf, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc0, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc1, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc2, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc3, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc4, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc5, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc6, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc7, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc8, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cc9, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cca, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9ccb, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9ccc, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9ccd, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cce, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9ccf, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cd0, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cd1, (const unsigned char[]){0x90}, 1 },
    { 0x01bf9cd2, (const unsigned char[]){0xe9,0xa1,0xfe,0xff,0xff}, 5 },
    { 0x021bc181, (const unsigned char[]){0x48,0x8d,0x3d,0x70,0x43,0x78,0x03}, 7 },
    { 0x021bc188, (const unsigned char[]){0x48,0x8b,0x3f}, 3 },
    { 0x021bc18b, (const unsigned char[]){0xc5,0xfa,0x59,0x87,0x64,0x02,0x00,0x00}, 8 },
    { 0x021bc193, (const unsigned char[]){0x90}, 1 },
    { 0x021bc194, (const unsigned char[]){0x90}, 1 },
    { 0x021bc195, (const unsigned char[]){0x90}, 1 },
    { 0x021bc196, (const unsigned char[]){0x90}, 1 },
    { 0x021bc197, (const unsigned char[]){0x90}, 1 },
    { 0x021bc198, (const unsigned char[]){0x90}, 1 },
    { 0x021bc199, (const unsigned char[]){0x90}, 1 },
    { 0x021bc19a, (const unsigned char[]){0x90}, 1 },
    { 0x021bc19b, (const unsigned char[]){0x90}, 1 },
    { 0x021bc19c, (const unsigned char[]){0x90}, 1 },
    { 0x021bc19d, (const unsigned char[]){0xe9,0x6e,0x01,0x00,0x00}, 5 },
    { 0x021bc308, (const unsigned char[]){0xe9,0x74,0xfe,0xff,0xff}, 5 },
    { 0x021bc30d, (const unsigned char[]){0x90}, 1 },
    { 0x021bc30e, (const unsigned char[]){0x90}, 1 },
    { 0x021bc30f, (const unsigned char[]){0x90}, 1 },
    { 0x02377cea, (const unsigned char[]){0xeb,0x24}, 2 },
    { 0x02377cec, (const unsigned char[]){0x48,0x8d,0x1d,0x05,0x88,0x5c,0x03}, 7 },
    { 0x02377cf3, (const unsigned char[]){0x48,0x8b,0x1b}, 3 },
    { 0x02377cf6, (const unsigned char[]){0xc5,0xfa,0x10,0x83,0x64,0x02,0x00,0x00}, 8 },
    { 0x02377cfe, (const unsigned char[]){0x90}, 1 },
    { 0x02377cff, (const unsigned char[]){0x90}, 1 },
    { 0x02377d00, (const unsigned char[]){0x90}, 1 },
    { 0x02377d01, (const unsigned char[]){0x90}, 1 },
    { 0x02377d02, (const unsigned char[]){0x90}, 1 },
    { 0x02377d03, (const unsigned char[]){0x90}, 1 },
    { 0x02377d04, (const unsigned char[]){0x90}, 1 },
    { 0x02377d05, (const unsigned char[]){0x90}, 1 },
    { 0x02377d06, (const unsigned char[]){0x90}, 1 },
    { 0x02377d07, (const unsigned char[]){0x90}, 1 },
    { 0x02377d08, (const unsigned char[]){0x90}, 1 },
    { 0x02377d09, (const unsigned char[]){0x90}, 1 },
    { 0x02377d0a, (const unsigned char[]){0x90}, 1 },
    { 0x02377d0b, (const unsigned char[]){0x90}, 1 },
    { 0x02377d0c, (const unsigned char[]){0x90}, 1 },
    { 0x02377d0d, (const unsigned char[]){0x90}, 1 },
    { 0x02377d0e, (const unsigned char[]){0xeb,0x42}, 2 },
    { 0x02377d48, (const unsigned char[]){0xeb,0xa2}, 2 },
    { 0x02418e3d, (const unsigned char[]){0x8b,0x83,0x64,0x02,0x00,0x00}, 6 },
    { 0x02418e43, (const unsigned char[]){0x89,0x45,0xc8}, 3 },
    { 0x02418e46, (const unsigned char[]){0x90}, 1 },
    { 0x02418e47, (const unsigned char[]){0x90}, 1 },
    { 0x02418e48, (const unsigned char[]){0x90}, 1 },
    { 0x02418e49, (const unsigned char[]){0x90}, 1 },
    { 0x02418e4a, (const unsigned char[]){0x90}, 1 },
    { 0x02418e4b, (const unsigned char[]){0x90}, 1 },
    { 0x02418e4c, (const unsigned char[]){0x90}, 1 },
    { 0x02418e4d, (const unsigned char[]){0x90}, 1 },
    { 0x02418e4e, (const unsigned char[]){0x90}, 1 },
    { 0x02418e4f, (const unsigned char[]){0x90}, 1 },
    { 0x02418e50, (const unsigned char[]){0x90}, 1 },
    { 0x02418e51, (const unsigned char[]){0x90}, 1 },
    { 0x02418e52, (const unsigned char[]){0x90}, 1 },
    { 0x02418e53, (const unsigned char[]){0x90}, 1 },
    { 0x02418e54, (const unsigned char[]){0x90}, 1 },
    { 0x02418e55, (const unsigned char[]){0x90}, 1 },
    { 0x02418e56, (const unsigned char[]){0x90}, 1 },
    { 0x02418e57, (const unsigned char[]){0x90}, 1 },
    { 0x02418e58, (const unsigned char[]){0x90}, 1 },
    { 0x02418e59, (const unsigned char[]){0x90}, 1 },
    { 0x02418e5a, (const unsigned char[]){0x90}, 1 },
    { 0x02418e5b, (const unsigned char[]){0x90}, 1 },
    { 0x02418e5c, (const unsigned char[]){0x90}, 1 },
    { 0x02418e5d, (const unsigned char[]){0x90}, 1 },
    { 0x02418e5e, (const unsigned char[]){0x90}, 1 },
    { 0x02418e5f, (const unsigned char[]){0x90}, 1 },
    { 0x02418e60, (const unsigned char[]){0x90}, 1 },
    { 0x02418e61, (const unsigned char[]){0x90}, 1 },
    { 0x02418e62, (const unsigned char[]){0x90}, 1 },
    { 0x02418e63, (const unsigned char[]){0x90}, 1 },
    { 0x02418e64, (const unsigned char[]){0x48,0x8d,0x05,0xa5,0x76,0x52,0x03}, 7 },
    { 0x0243487e, (const unsigned char[]){0x41,0xc7,0x44,0x24,0x18,0x89,0x88,0x88,0x3c}, 9 },
    { 0x02434887, (const unsigned char[]){0x48,0xb9,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00}, 10 },
    { 0x02483ec1, (const unsigned char[]){0xc3}, 1 },
    { 0x02483ec2, (const unsigned char[]){0x90}, 1 },
    { 0x02483ec3, (const unsigned char[]){0x90}, 1 },
    { 0x02483ec4, (const unsigned char[]){0x90}, 1 },
    { 0x02483ec5, (const unsigned char[]){0x90}, 1 },
    { 0x02715d71, (const unsigned char[]){0xe8,0x81,0x09,0x00,0x00}, 5 },
    { 0x02715d76, (const unsigned char[]){0x90}, 1 },
    { 0x02715d77, (const unsigned char[]){0x90}, 1 },
    { 0x02715d78, (const unsigned char[]){0x90}, 1 },
    { 0x020367c7, (const unsigned char[]){0x48,0x8d,0x35,0x1c,0xd2,0xc7,0x02}, 7 },
    { 0x020369e8, (const unsigned char[]){0x48,0x8d,0x35,0xb5,0xcf,0xc7,0x02}, 7 },
    { 0x02fbf178, (const unsigned char[]){0x48,0x31,0xc0,0xc3}, 4 },
};
static const unsigned g_fps_unlock_count = sizeof(g_fps_unlock)/sizeof(g_fps_unlock[0]);
static const bb_patch_t g_motion_blur_off[] = {
    { 0x026a057b, (const unsigned char[]){0xeb,0x16}, 2 },
};
static const unsigned g_motion_blur_off_count = sizeof(g_motion_blur_off)/sizeof(g_motion_blur_off[0]);
static const bb_patch_t g_chromatic_off[] = {
    { 0x0269faa8, (const unsigned char[]){0xc7,0x83,0xac,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x90,0x90}, 12 },
};
static const unsigned g_chromatic_off_count = sizeof(g_chromatic_off)/sizeof(g_chromatic_off[0]);
static const bb_patch_t g_no_vsync[] = {
    { 0x025b3271, (const unsigned char[]){0x48,0x31,0xf6}, 3 },
    { 0x0243487e, (const unsigned char[]){0x41,0xc7,0x44,0x24,0x18,0x6f,0x12,0x83,0x3a}, 9 },
};
static const unsigned g_no_vsync_count = sizeof(g_no_vsync)/sizeof(g_no_vsync[0]);

/* ---- 1440p tables (Kyo via NeoEnabler, 2K variant only) ---- */
#if BB_RES_MODE == 2
static const bb_patch_t g_res1440[] = {
    { 0x02fc0e10, (const unsigned char[]){0x48,0x83,0xc4,0x08,0xe8,0x77,0x51,0x4c,0xfe,0x85,0xc0,0x74,0x37,0x48,0x89,0xc2,0x48,0xc1,0xea,0x20,0x3d,0x00,0x00,0x87,0x00,0x77,0x07,0xb8,0x00,0x00,0x87,0x00,0xeb,0x0c,0x3d,0x00,0x00,0x40,0x02,0x73,0x05,0xb8,0x00,0x00,0x40,0x02,0x81,0xfa,0x00,0x00,0x01,0x00,0x73,0x05,0xba,0x00,0x00,0x01,0x00,0x89,0xc0,0x48,0xc1,0xe2,0x20,0x48,0x09,0xd0,0xe9,0xc9,0x51,0xb1,0xff}, 73 },
    { 0x04d3dcd0, (const unsigned char[]){0xff,0x34,0x25,0x30,0x57,0x7e,0x05,0xeb,0x11,0xff,0x34,0x25,0x28,0x57,0x7e,0x05,0xf6,0x05,0xf5,0x01,0x00,0x00,0x04,0x75,0x01,0xc3,0x50,0x53,0x51,0x52,0x56,0x57,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x9c,0x41,0x89,0xfc,0x49,0x89,0xf5,0x49,0x89,0xd6,0x83,0x3d,0xcf,0x01,0x00,0x00,0x01,0x75,0x60,0x48,0x8b,0x44,0x24,0x78,0x48,0x89,0x05,0xc9,0x01,0x00,0x00,0x44,0x89,0x25,0xbe,0x01,0x00,0x00,0x31,0xdb,0x44,0x39,0xe3,0x73,0x27,0x83,0xfb,0x10,0x73,0x22,0x49,0x8b,0x44,0xdd,0x00,0x48,0x8d,0x0d,0xb2,0x01,0x00,0x00,0x48,0x89,0x04,0xd9,0x41,0x8b,0x04,0x9e,0x48,0x8d,0x0d,0x23,0x02,0x00,0x00,0x89,0x04,0x99,0xff,0xc3,0xeb,0xd4,0xc7,0x05,0x82,0x01,0x00,0x00,0x02,0x00,0x00,0x00,0xf3,0x90,0x83,0x3d,0x79,0x01,0x00,0x00,0x02,0x74,0xf5,0xc7,0x05,0x6d,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x41,0x81,0xfc,0x00,0x04,0x00,0x00,0x0f,0x87,0x3e,0x01,0x00,0x00,0x31,0xdb,0x44,0x39,0xe3,0x0f,0x83,0x33,0x01,0x00,0x00,0x4d,0x8b,0x44,0xdd,0x00,0x45,0x8b,0x0c,0x9e,0x41,0xc1,0xe9,0x02,0x4d,0x85,0xc0,0x0f,0x84,0x16,0x01,0x00,0x00,0x31,0xc9,0x44,0x39,0xc9,0x0f,0x83,0x0b,0x01,0x00,0x00,0x41,0x8b,0x04,0x88,0x89,0xc2,0xc1,0xea,0x1e,0x83,0xfa,0x02,0x75,0x04,0xff,0xc1,0xeb,0xe5,0x83,0xfa,0x03,0x0f,0x85,0xf0,0x00,0x00,0x00,0x41,0x89,0xc2,0x41,0xc1,0xea,0x10,0x41,0x81,0xe2,0xff,0x3f,0x00,0x00,0x41,0x83,0xc2,0x02,0x42,0x8d,0x14,0x11,0x44,0x39,0xca,0x0f,0x87,0xd1,0x00,0x00,0x00,0x41,0x89,0xc3,0x41,0xc1,0xeb,0x08,0x41,0x81,0xe3,0xff,0x00,0x00,0x00,0x41,0x83,0xfb,0x69,0x0f,0x85,0xb1,0x00,0x00,0x00,0x41,0x8b,0x7c,0x88,0x04,0x81,0xe7,0xff,0xff,0x00,0x00,0x44,0x8d,0x59,0x02,0x44,0x8d,0x79,0x02,0x41,0x39,0xd3,0x0f,0x83,0x95,0x00,0x00,0x00,0x83,0xff,0x10,0x75,0x13,0xf6,0x05,0xb6,0x00,0x00,0x00,0x01,0x74,0x7d,0x43,0x81,0x24,0x98,0xff,0xff,0xff,0xdf,0xeb,0x73,0x81,0xff,0xaf,0x02,0x00,0x00,0x75,0x10,0xf6,0x05,0x9b,0x00,0x00,0x00,0x10,0x74,0x62,0x43,0x83,0x0c,0x98,0x01,0xeb,0x5b,0x89,0xf8,0x2d,0x18,0x03,0x00,0x00,0x83,0xf8,0x78,0x73,0x4f,0x83,0xf8,0x0f,0x72,0x05,0x83,0xe8,0x0f,0xeb,0xf6,0x83,0xf8,0x04,0x75,0x13,0xf6,0x05,0x70,0x00,0x00,0x00,0x02,0x74,0x37,0x43,0x81,0x24,0x98,0xff,0xdf,0xff,0xff,0xeb,0x2d,0x83,0xf8,0x05,0x75,0x28,0xf6,0x05,0x58,0x00,0x00,0x00,0x08,0x74,0x1f,0x45,0x39,0xfb,0x74,0x1a,0x43,0x8b,0x04,0x98,0x83,0xe0,0x1f,0x83,0xf8,0x0a,0x74,0x05,0x83,0xf8,0x0c,0x75,0x09,0x43,0x81,0x4c,0x98,0xfc,0x00,0x00,0x00,0x80,0xff,0xc7,0x41,0xff,0xc3,0xe9,0x62,0xff,0xff,0xff,0x44,0x01,0xd1,0xe9,0xec,0xfe,0xff,0xff,0xff,0xc3,0xe9,0xc4,0xfe,0xff,0xff,0x0f,0xae,0xf8,0x9d,0x41,0x5f,0x41,0x5e,0x41,0x5d,0x41,0x5c,0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x5f,0x5e,0x5a,0x59,0x5b,0x58,0xc3,0x0f,0x1f,0x00,0x0c,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, 736 },
    { 0x00e73a60, (const unsigned char[]){0x31,0xc0,0xc3}, 3 },
    { 0x00e73aa0, (const unsigned char[]){0x31,0xc0,0xc3}, 3 },
    { 0x00fc96ed, (const unsigned char[]){0xeb,0x13}, 2 },
    { 0x00fc96fd, (const unsigned char[]){0x90,0x90,0x90,0x90,0x90}, 5 },
    { 0x00fe93d1, (const unsigned char[]){0x90,0x90,0x90,0x90,0x90}, 5 },
    { 0x00ff2952, (const unsigned char[]){0x90,0x90,0x90,0x90,0x90}, 5 },
    { 0x00ff2975, (const unsigned char[]){0x90,0x90,0x90,0x90,0x90}, 5 },
    { 0x00ff35c2, (const unsigned char[]){0x90,0x90,0x90,0x90,0x90}, 5 },
    { 0x00ff35e9, (const unsigned char[]){0x90,0x90,0x90,0x90,0x90}, 5 },
    { 0x00ff37a2, (const unsigned char[]){0x90,0x90,0x90,0x90,0x90}, 5 },
    { 0x00ff37c9, (const unsigned char[]){0x90,0x90,0x90,0x90,0x90}, 5 },
    { 0x019e83af, (const unsigned char[]){0xb8,0x80,0x07,0x00}, 4 },
    { 0x019e83b3, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x01a44357, (const unsigned char[]){0xb8,0x80,0x07,0x00}, 4 },
    { 0x01a4435b, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x01a44365, (const unsigned char[]){0xb8,0x38,0x04,0x00}, 4 },
    { 0x01a44369, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x01a44c55, (const unsigned char[]){0xb8,0x80,0x07,0x00}, 4 },
    { 0x01a44c59, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x01a44c63, (const unsigned char[]){0xb8,0x38,0x04,0x00}, 4 },
    { 0x01a44c67, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x01a452c7, (const unsigned char[]){0xb8,0x80,0x07,0x00}, 4 },
    { 0x01a452cb, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x01a452d5, (const unsigned char[]){0xb8,0x38,0x04,0x00}, 4 },
    { 0x01a452d9, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x01ffd491, (const unsigned char[]){0xb8,0x80,0x07,0x00}, 4 },
    { 0x01ffd495, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x01ffd4d1, (const unsigned char[]){0xb8,0x38,0x04,0x00}, 4 },
    { 0x01ffd4d5, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x0212c674, (const unsigned char[]){0xbe,0x80,0x07,0x00}, 4 },
    { 0x0212c678, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x0212c67c, (const unsigned char[]){0x00}, 1 },
    { 0x0212c6a4, (const unsigned char[]){0xbe,0x38,0x04,0x00}, 4 },
    { 0x0212c6a8, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x0212c6ac, (const unsigned char[]){0x00}, 1 },
    { 0x02196a6b, (const unsigned char[]){0xb8,0x00,0x0a,0x00}, 4 },
    { 0x02196a6f, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x02196a7a, (const unsigned char[]){0xb8,0xa0,0x05,0x00}, 4 },
    { 0x02196a7e, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x02358554, (const unsigned char[]){0xb8,0x00,0x0a,0x00}, 4 },
    { 0x02358558, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x0235855d, (const unsigned char[]){0xb9,0xa0,0x05,0x00}, 4 },
    { 0x02358561, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x02358565, (const unsigned char[]){0x00}, 1 },
    { 0x0241848f, (const unsigned char[]){0xb8,0x80,0x07,0x00}, 4 },
    { 0x02418493, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x02418498, (const unsigned char[]){0xb9,0x38,0x04,0x00}, 4 },
    { 0x0241849c, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x024184a0, (const unsigned char[]){0x00}, 1 },
    { 0x02438bb9, (const unsigned char[]){0xb8,0x80,0x07,0x00}, 4 },
    { 0x02438bbd, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x02438bc7, (const unsigned char[]){0xb8,0x38,0x04,0x00}, 4 },
    { 0x02438bcb, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x02438f59, (const unsigned char[]){0xb8,0x80,0x07,0x00}, 4 },
    { 0x02438f5d, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x02438f67, (const unsigned char[]){0xb8,0x38,0x04,0x00}, 4 },
    { 0x02438f6b, (const unsigned char[]){0x00,0x0f,0x1f,0x40}, 4 },
    { 0x024b56d2, (const unsigned char[]){0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90}, 11 },
    { 0x02594aa6, (const unsigned char[]){0x41,0x8d,0x4d,0xff,0x83,0xf9,0x7f,0x77,0x18,0xc7,0x84,0x24,0xa0,0x00,0x00,0x00,0x00,0x0a,0x00,0x00,0xc7,0x84,0x24,0xa4,0x00,0x00,0x00,0xa0,0x05,0x00,0x00,0xeb,0x1e,0x41,0x8b,0x8c,0xc4,0x80,0x01,0x00,0x00,0x89,0x8c,0x24,0xa0,0x00,0x00,0x00,0x41,0x8b,0x8c,0xc4,0x84,0x01,0x00,0x00,0x89,0x8c,0x24,0xa4,0x00,0x00,0x00,0x4d,0x8d,0xb4,0xc4,0x84,0x01,0x00,0x00,0xc6,0x84,0x24,0xb0,0x00,0x00,0x00,0x57,0xc7,0x84,0x24,0xa8,0x00,0x00,0x00,0x3c,0x00,0x00,0x00,0xc6,0x84,0x24,0xac,0x00,0x00,0x00,0x01,0x49,0x8b,0x8c,0xc4,0x88,0x01,0x00,0x00,0x48,0x89,0x8c,0x24,0xbc,0x00,0x00,0x00,0xc6,0x84,0x24,0xc4,0x00,0x00,0x00,0x03,0xc6,0x84,0x24,0xc8,0x00,0x00,0x00,0x03,0x90}, 131 },
    { 0x026c3de4, (const unsigned char[]){0xb8,0xa0,0x00,0x00,0x00}, 5 },
    { 0x026c3df0, (const unsigned char[]){0xb8,0x5a,0x00,0x00,0x00,0x90}, 6 },
    { 0x026c45ba, (const unsigned char[]){0x48,0xb8,0xa0,0x00,0x00,0x00,0x5a,0x00,0x00,0x00,0x48,0x89,0x84,0x24,0x00,0x02,0x00,0x00,0x90,0x90,0x90}, 21 },
    { 0x04b36dd8, (const unsigned char[]){0x00,0x00,0xf0,0xae,0x00,0x00,0x00,0x00}, 8 },
    { 0x055289f8, (const unsigned char[]){0x00,0x0a,0x00,0x00}, 4 },
    { 0x055289fc, (const unsigned char[]){0xa0,0x05,0x00,0x00}, 4 },
};
static const unsigned g_res1440_count = sizeof(g_res1440)/sizeof(g_res1440[0]);
#endif
#if BB_RES_MODE == 2
static const unsigned char g_mask0_pat[] = {0x8b,0x95,0x7c,0xfe,0xff,0xff,0x44,0x8b,0x85,0x78,0xfe,0xff,0xff,0x45,0x89,0xf9,0xe8,0x6e,0xff,0x9a,0xfe,0xb9,0x05,0x00,0x00,0x00,0x85,0xc0,0x0f,0x84,0x97,0x03,0x00,0x00,0x44,0x88,0xa5};
static const unsigned char g_mask0_wild[] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const unsigned char g_mask0_val[] = {0xe8,0xee,0xad,0x4e,0x00};
static const unsigned char g_mask1_pat[] = {0x24,0x54,0x48,0xc1,0xe1,0x20,0x48,0x09,0xc1,0x48,0x8b,0x45,0x28,0x48,0x89,0x08,0x41,0x80,0x4f,0x03,0x20,0x41,0x80,0x67,0x28,0xfe,0x8b,0x00,0x89,0x44,0x24,0x40,0x48,0xc7,0x84,0x24,0x58};
static const unsigned char g_mask1_wild[] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const unsigned char g_mask1_val[] = {0x41,0x80,0x4f,0x03,0x00};
static const unsigned char g_mask2_pat[] = {0xff,0x25,0x42,0x51,0x82,0x02,0x68,0x12,0x02,0x00,0x00,0xe9,0xc0,0xde,0xff,0xff,0xff,0x25,0x3a,0x51,0x82,0x02,0x68,0x13,0x02,0x00,0x00,0xe9,0xb0,0xde,0xff,0xff,0xff,0x25,0x32,0x51,0x82,0x02,0x68,0x14,0x02,0x00,0x00,0xe9,0xa0,0xde,0xff,0xff,0xff,0x25,0x2a,0x51,0x82,0x02};
static const unsigned char g_mask2_wild[] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const unsigned char g_mask2_val[] = {0xe9,0xec,0xd6,0xd7,0x01,0x90,0x68,0x13,0x02,0x00,0x00,0xe9,0xb0,0xde,0xff,0xff,0xe9,0xd3,0xd6,0xd7,0x01,0x90};
static const unsigned char g_mask3_pat[] = {0x00,0x09,0xc8,0x41,0x89,0x46,0x20,0xb8,0xff,0xdf,0xf7,0xff,0x41,0x23,0x46,0x10,0x0d,0x00,0x20,0x00,0x00,0x41,0x89,0x46,0x10,0x8b,0x5c,0x24,0x18,0x48,0x83,0x7d,0x28,0x00,0x0f,0x84,0xf9};
static const unsigned char g_mask3_wild[] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const unsigned char g_mask3_val[] = {0x0d,0x00,0x00,0x00,0x00};
static const unsigned char g_mask4_pat[] = {0x00,0x00,0x00,0x00,0xb8,0xff,0xdf,0xff,0xff,0x23,0x47,0x10,0x40,0x0f,0xb6,0xce,0xc1,0xe1,0x0d,0x09,0xc1,0x89,0x4f,0x10,0xc3,0x66,0x66,0x2e,0x0f,0x1f,0x84,0x00,0x00,0x00,0x00};
static const unsigned char g_mask4_wild[] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const unsigned char g_mask4_val[] = {0x83,0xe1,0x00};
static const bb_mask_t g_res_masks[] = {
    { g_mask0_pat, g_mask0_wild, 37, g_mask0_val, 5, 16 },
    { g_mask1_pat, g_mask1_wild, 37, g_mask1_val, 5, 16 },
    { g_mask2_pat, g_mask2_wild, 54, g_mask2_val, 22, 16 },
    { g_mask3_pat, g_mask3_wild, 37, g_mask3_val, 5, 16 },
    { g_mask4_pat, g_mask4_wild, 35, g_mask4_val, 3, 16 },
};
static const unsigned g_res_masks_count = sizeof(g_res_masks)/sizeof(g_res_masks[0]);
#endif

static void hex16(char *out, size_t outsz, const unsigned char *p, unsigned long n) {
    size_t o = 0;
    if (n > 16) n = 16;
    for (unsigned long i = 0; i < n && o + 3 < outsz; i++) o += snprintf(out + o, outsz - o, "%02x", p[i]);
    out[o] = 0;
}

/* fps60 patcher_apply style: resolve all, read-before + log each line,
 * skip if already patched, abort table on first failure. */
static int apply_table_checked(int pid, unsigned long text_base, const bb_patch_t *t,
                               unsigned n, const char *name) {
    int ok = 0, skipped = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned long addr = text_base + (t[i].off - BB_NO_ASLR_BASE);
        unsigned char *before = calloc(1, t[i].len ? t[i].len : 1);
        if (!before) { log_line("%s: OOM at line %u — aborting table", name, i); return -1; }
        if (kernel_proc_copyout(pid, addr, before, t[i].len) != 0) {
            log_line("%s line %u @0x%lx (+0x%lx) READ FAILED errno=%d — aborting (no writes after this)",
                     name, i, addr, t[i].off - BB_NO_ASLR_BASE, errno);
            free(before); return -1;
        }
        char hb[64]; hex16(hb, sizeof(hb), before, t[i].len);
        if (!memcmp(before, t[i].data, t[i].len)) {
            log_line("%s line %u @+0x%lx already patched (skip) was=%s", name, i, t[i].off - BB_NO_ASLR_BASE, hb);
            free(before); skipped++; continue;
        }
        int r = kernel_proc_copyin(pid, t[i].data, addr, t[i].len);
        log_line("%s line %u @+0x%lx len=%lu was=%s write=%d%s", name, i,
                 t[i].off - BB_NO_ASLR_BASE, t[i].len, hb, r, r ? " FAILED" : "");
        free(before);
        if (r) { log_line("%s: aborting table at line %u", name, i); return -1; }
        ok++;
    }
    log_line("%s: applied %d, already-patched %d, failed 0", name, ok, skipped);
    return 0;
}

/* Single-pattern scan over the module image (fps60 patcher_scan style). */
static int scan_pattern(int pid, unsigned long base, unsigned long limit,
                        const unsigned char *pat, const unsigned char *wild,
                        unsigned long plen, unsigned long *found) {
    const unsigned long CHUNK = 1024*1024;
    unsigned char *buf = malloc(CHUNK + plen);
    if (!buf) return -1;
    unsigned long keep = 0, pos = 0, want = CHUNK;
    int rc = -1;
    while (pos < limit) {
        unsigned long got = want;
        if (got > limit - pos) got = limit - pos;
        if (kernel_proc_copyout(pid, base + pos, buf + keep, got) != 0) {
            if (want > 4096) { want /= 2; continue; }
            break;
        }
        unsigned long avail = keep + got;
        if (avail >= plen) {
            for (unsigned long j = 0; j + plen <= avail; j++) {
                int m = 1;
                for (unsigned long k = 0; k < plen; k++)
                    if (!wild[k] && buf[j+k] != pat[k]) { m = 0; break; }
                if (m) { *found = base + pos - keep + j; rc = 0; break; }
            }
            if (rc == 0) break;
        }
        pos += got;
        keep = (plen - 1 < avail) ? plen - 1 : avail;
        memmove(buf, buf + avail - keep, keep);
    }
    free(buf);
    return rc;
}

#if BB_RES_MODE == 2
static int apply_masks_checked(int pid, unsigned long text_base, unsigned long mod_size) {
    unsigned long limit = mod_size ? mod_size : (512ul*1024*1024);
    int fail = 0;
    for (unsigned i = 0; i < g_res_masks_count; i++) {
        unsigned long found = 0;
        if (scan_pattern(pid, text_base, limit, g_res_masks[i].pat, g_res_masks[i].wild,
                         g_res_masks[i].plen, &found) != 0) {
            log_line("res1440 mask %u: pattern NOT FOUND (table incomplete)", i);
            fail++; continue;
        }
        unsigned long addr = found + (unsigned long)g_res_masks[i].off;
        unsigned char before[32] = {0};
        unsigned long vl = g_res_masks[i].vlen < sizeof(before) ? g_res_masks[i].vlen : sizeof(before);
        char hb[64] = "-";
        if (kernel_proc_copyout(pid, addr, before, vl) == 0) hex16(hb, sizeof(hb), before, vl);
        int r = kernel_proc_copyin(pid, g_res_masks[i].val, addr, g_res_masks[i].vlen);
        log_line("res1440 mask %u: found @+0x%lx was=%s write=%d", i, found - text_base, hb, r);
        if (r) fail++;
    }
    return fail;
}
#endif

/* STRICT gates (v5): PS5 eboot.bin modules start with the interpreter
 * string "/libexec/ld-elf." at mapbase (the ELF header sits after it),
 * NOT with ELF magic \u2014 v3's ELF check therefore refused a correct base.
 * Gate 1: ld-elf string at base + sane module size. Gate 2: APP_VER 01.09
 * via param.sfo (multi-path), else via /app0/sce_sys/param.sfo in-process.
 * Any failure refuses ALL writes. Returns 0 ok. */
static int app_ver_from_app0(char *out, size_t outsz) {
    static const char *paths[] = {"/app0/sce_sys/param.sfo", "/app0/param.sfo"};
    for (unsigned i = 0; i < sizeof(paths)/sizeof(paths[0]); i++) {
        int fd = open(paths[i], O_RDONLY);
        if (fd < 0) continue;
        struct stat st;
        if (fstat(fd, &st) < 0 || st.st_size < 0x200 || st.st_size > 1024*1024) { close(fd); continue; }
        unsigned char *buf = malloc(st.st_size);
        if (!buf) { close(fd); continue; }
        ssize_t got = read(fd, buf, st.st_size); close(fd);
        if (got < 0x200) { free(buf); continue; }
        unsigned int magic   = *(unsigned int*)(buf+0x00);
        unsigned int key_off = *(unsigned int*)(buf+0x08);
        unsigned int data_off= *(unsigned int*)(buf+0x0c);
        unsigned int count   = *(unsigned int*)(buf+0x10);
        if (magic != 0x46535000u || count > 512) { free(buf); continue; }
        for (unsigned e = 0; e < count; e++) {
            unsigned char *en = buf + 20 + e*16;
            if (en + 16 > buf + got) break;
            unsigned short krel = *(unsigned short*)(en+0x00);
            unsigned int vlen   = *(unsigned int*)(en+0x04);
            unsigned int rel    = *(unsigned int*)(en+0x0c) + data_off;
            unsigned int kpos   = key_off + krel;
            if (kpos >= (unsigned)got || rel + vlen > (unsigned)got) continue;
            if (!strncmp((const char*)(buf+kpos), "APP_VER", 8)) {
                size_t c = vlen < outsz-1 ? vlen : outsz-1;
                memcpy(out, buf+rel, c); out[c] = 0;
                free(buf); return 0;
            }
        }
        free(buf);
    }
    return -1;
}
static int gates_ok(int pid, unsigned long text_base, unsigned long mod_size, const char *title) {
    unsigned char hdr[32] = {0};
    if (kernel_proc_copyout(pid, text_base, hdr, sizeof(hdr)) != 0) {
        log_line("GATE FAIL: cannot read module base (errno=%d) \u2014 refusing to write", errno);
        return -1;
    }
    log_line("eboot first32: %.32s | %02x %02x %02x %02x",
             hdr, hdr[0], hdr[1], hdr[2], hdr[3]);
    if (memcmp(hdr, "/libexec/ld-elf.", 16) != 0) {
        log_line("GATE FAIL: base 0x%lx does not start with /libexec/ld-elf. \u2014 wrong base/process, refusing", text_base);
        return -1;
    }
    if (mod_size < 0x1000000UL || mod_size > 0x20000000UL) {
        log_line("GATE FAIL: implausible module size 0x%lx \u2014 refusing", mod_size);
        return -1;
    }
    log_line("gate1 OK: ld-elf interpreter at base 0x%lx, module size 0x%lx", text_base, mod_size);
    char app_ver[16] = {0};
    int rc = (title && title[0]) ? sfo_app_ver(title, app_ver, sizeof(app_ver)) : -1;
    log_line("sfo %s APP_VER=%s rc=%d", title ? title : "(none)", rc == 0 ? app_ver : "?", rc);
    if (rc != 0) {
        rc = app_ver_from_app0(app_ver, sizeof(app_ver));
        log_line("app0 fallback APP_VER=%s rc=%d", rc == 0 ? app_ver : "?", rc);
    }
    if (rc != 0) {
        log_line("GATE FAIL: APP_VER not readable via appmeta or /app0 — refusing all writes");
        return -1;
    }
    if (strncmp(app_ver, "01.09", 5)) {
        log_line("GATE FAIL: APP_VER=%s is not 01.09 — offsets are for 1.09 only", app_ver);
        return -1;
    }
    log_line("gates OK: ld-elf base verified, APP_VER 01.09");
    return 0;
}

/* ---- v7 helpers: persistent watcher with crash-loop guard ---- */
static int pid_exists(int pid) {
    proc_list_t pl;
    /* Transient sysctl failure must NOT look like "game exited" (v6 could
     * false-trigger during heavy boot). Assume alive on failure; the
     * monitor debounces real exits with 3 consecutive successful scans. */
    if (proc_list_get(&pl)) return 1;
    struct kinfo_proc *ki; char *cur = NULL; int found = 0;
    while ((ki = proc_list_next(&pl, &cur))) {
        if ((int)ki->ki_pid == pid) { found = 1; break; }
    }
    free(pl.buf);
    return found;
}

static int apply_patches_for(int target, unsigned long text_base, unsigned long mod_size) {
    int rc = 0;
#if BB_RES_MODE == 0
    /* Safe isolation test: Lance FPS table only. */
    if (apply_table_checked(target, text_base, g_fps_unlock, g_fps_unlock_count, "fps-unlock") != 0) rc = 1;
#elif BB_RES_MODE == 3
    {
        unsigned int w = 1920, h = 1080;
        unsigned long a1 = text_base + (0x055289f8ULL - BB_NO_ASLR_BASE);
        unsigned long a2 = text_base + (0x055289fcULL - BB_NO_ASLR_BASE);
        unsigned int bw = 0, bh = 0;
        kernel_proc_copyout(target, a1, &bw, 4);
        kernel_proc_copyout(target, a2, &bh, 4);
        log_line("res1080 words was=%ux%u", bw, bh);
        int r1 = kernel_proc_copyin(target, &w, a1, 4);
        int r2 = kernel_proc_copyin(target, &h, a2, 4);
        log_line("res1080 writes: w=%d h=%d", r1, r2);
        if (r1 || r2) rc = 1;
    }
    if (apply_table_checked(target, text_base, g_fps_unlock, g_fps_unlock_count, "fps-unlock") != 0) rc = 1;
#else
    if (apply_table_checked(target, text_base, g_preamble, g_preamble_count, "preamble") != 0) rc = 1;
    else if (apply_table_checked(target, text_base, g_fps_unlock, g_fps_unlock_count, "fps-unlock") != 0) rc = 1;
    else if (apply_table_checked(target, text_base, g_motion_blur_off, g_motion_blur_off_count, "motion-blur-off") != 0) rc = 1;
    else if (apply_table_checked(target, text_base, g_chromatic_off, g_chromatic_off_count, "chromatic-off") != 0) rc = 1;
    else if (apply_table_checked(target, text_base, g_no_vsync, g_no_vsync_count, "no-vsync") != 0) rc = 1;
#if BB_RES_MODE == 2
    else if (apply_table_checked(target, text_base, g_res1440, g_res1440_count, "res1440") != 0) rc = 1;
    else if (apply_masks_checked(target, text_base, mod_size)) rc = 1;
#endif
#endif
    return rc;
}

int main(void) {
    notify("Bloodborne unlock v7 started");
    logf = fopen("/data/bb-unlock.log", "a");
    log_line("bb-unlock v7 starting pid=%d res_mode=%d (%dx%d) - persistent watcher: send ONCE per console boot, auto-patches every game launch",
             (int)getpid(), BB_RES_MODE, BB_RES_W, BB_RES_H);
    /* v7 = v5 apply timing (patch at game START, proven stable for hours)
     * + v6 persistent watcher + crash-loop guard.
     * v6's 15s audio delay moved writes into mid-gameplay (hot code paths)
     * and the game crashed right after writing; the watcher then
     * re-patched every relaunch = infinite crash loop (user log 2027-01-01:
     * 128/128 writes ok, game exited immediately after "done rc=0").
     * v7: (1) no delay - apply at detection like v5; (2) if the game dies
     * within 60s of a successful apply, auto-patch turns OFF for this boot
     * and the payload exits (breaks the loop; reboot + resend to retry);
     * (3) pid-exit detection debounced (3 consecutive misses) and treats
     * transient sysctl failure as alive. */
    for (;;) {
        int target = -1;
        unsigned long text_base = 0, mod_size = 0;
        char title[32] = {0};
        int waited_ms = 0, announced = 0;
        while (target < 0) {
            if (find_target(&target, &text_base, &mod_size, title, sizeof(title), 0)) break;
            target = -1;
            if (!announced) {
                log_line("waiting for Bloodborne to start (send payload once, then launch game anytime)");
                notify("BB unlock v7: waiting... launch Bloodborne");
                announced = 1;
            }
            usleep(100000);
            waited_ms += 100;
            if (waited_ms > 0 && waited_ms % 60000 == 0)
                log_line("still waiting for Bloodborne (%ds)...", waited_ms / 1000);
        }
        log_line("game started: pid=%d title=%s text_base=0x%lx mod_size=0x%lx", target, title, text_base, mod_size);
        int rc = 0;
        time_t t_apply = 0;
        if (gates_ok(target, text_base, mod_size, title) != 0) {
            log_line("gates refused for pid=%d - no writes; watcher re-arms on next launch", target);
            notify("BB unlock v7: safety gate refused - see log");
            rc = 1;
        } else {
            rc = apply_patches_for(target, text_base, mod_size);
            t_apply = time(NULL);
            log_line("done rc=%d", rc);
            if (rc == 0) notify("Bloodborne: FPS unlocked + patches applied (v7)");
            else notify("BB unlock v7: stopped on error - check /data/bb-unlock.log");
        }
        /* Monitor this pid until it exits (3 consecutive successful scans
         * without it), then re-arm - unless it died right after a good
         * apply (crash-loop guard). */
        log_line("watching pid=%d until it exits (close game anytime; next launch auto-patches)", target);
        int misses = 0;
        while (misses < 3) {
            usleep(1000000);
            if (pid_exists(target)) misses = 0; else misses++;
        }
        long alive_s = t_apply ? (long)(time(NULL) - t_apply) : -1;
        if (rc == 0 && alive_s >= 0 && alive_s < 60) {
            log_line("CRASH GUARD: game pid=%d died %lds after patch - auto-patch OFF for this boot (loop broken). Reboot console, resend, and launch game so patch lands at title screen.", target, alive_s);
            notify("BB unlock v7: game crashed after patch - auto-patch OFF. Reboot + resend, patch at title screen");
            if (logf) fclose(logf);
            return 1;
        }
        log_line("game pid=%d exited (alive %lds after apply) - watcher re-armed for next launch", target, alive_s);
        notify("BB unlock v7: game closed - launch again, patch reapplies automatically");
    }
    return 0; /* unreachable */
}
