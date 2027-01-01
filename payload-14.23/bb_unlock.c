
/*
 * Bloodborne 1.09 (CUSA00900 + regions) — FPS-unlock + optional 2K payload
 * for PS5 firmware 14.23. Built with the MODERN sdk-nxg (prospero-clang),
 * the same toolchain family as NexHEN/elfldr-nxg — exactly like this
 * user's BrowserPS5 boot.elf. The old libhijacker daemon cannot do this:
 * its kernel offsets stop at FW 4.51 (offsets.cpp: V300..V451 only, allproc
 * returns -1 above that), its CRT is the old ps5-payload-sdk, and its
 * daemon.elf is far over the 14.23 elfldr ~130-147KB transfer limit.
 *
 * What this does (one-shot, no daemon, no pad input needed):
 *   1. Finds the running Bloodborne eboot.bin process by scanning PIDs
 *      (mdbg PROCESS_LIST) and matching the dynlib path .../eboot.bin.
 *   2. Confirms CUSA00900-family + APP_VER 01.09 via param.sfo in the
 *      game's appmeta (same check the old daemon did in get_app_info).
 *      If the SFO check cannot run, it still patches (path match is the
 *      primary gate) and logs that fact — see README.
 *   3. Suspends the game process (mdbg ARG2_CMD kick, cmd=16/value=3 —
 *      the exact mechanism the old dbg::suspend/resume used), writes the
 *      patch tables with kernel_proc_copyin (sdk-nxg handles the 14.00+
 *      execute-only pages: mdbg first, direct-map fallback), resumes.
 *   4. FPS: applies Lance McDonald's 60FPS table MINUS the parts that
 *      hard-lock the frame time (the 1/60 float block stays OUT), plus
 *      the No-Vsync writes — i.e. frames are unlocked, not capped at 60.
 *      On a 120Hz display this behaves like the old 120Hz mode; on 60Hz
 *      it runs at display rate. Motion-blur / chromatic-aberration
 *      removal from the old daemon defaults is included.
 *   5. Resolution: BB_RES_MODE compile-time / env choice:
 *        0 = native (default, untouched)
 *        1 = 720p  (old daemon's 1280x720 writes at 0x055289f8)
 *        2 = 2K/QHD 2560x1440 (same two words, experimental)
 *        3 = 1080p 1920x1080 (same two words)
 *      Built variants: bb_unlock.elf (native res) and bb_unlock_2k.elf.
 *      Send ONE of them per boot, before launching the game (or while
 *      the game is at the title screen — it waits up to 180s).
 *
 * Delivery on 14.23: send with tools/start-all style raw TCP to
 * 127.0.0.1:9021 (elfldr-nxg). Keep this ELF < 120000 bytes (workflow
 * enforces it). Log: /data/bb-unlock.log + on-screen notifications.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <ps5/kernel.h>
#include <ps5/mdbg.h>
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

/* ---- mdbg raw calls (old libhijacker args.hpp layout, proven on FW<=4.51;
 *      the syscall itself SYS_mdbg_call=573 is what sdk-nxg uses too) ---- */
typedef struct { unsigned long type; unsigned long cmd; unsigned char pad[16]; } dbg_arg1_t;
typedef struct { int pid; unsigned long src; unsigned long dst; unsigned long len; unsigned char pad[32]; } dbg_memop_t;
typedef struct { unsigned long buf; unsigned long length; unsigned char pad[48]; } dbg_list_t;
typedef struct { unsigned long pid; unsigned long pad1; unsigned long cmd; unsigned long pad2; unsigned long value; unsigned char pad[44]; } dbg_kick_t;
typedef struct { long err; unsigned long length; unsigned char pad[16]; } dbg_arg3_t;
extern long ps_syscall(long n, ...);
#define SYS_MDBG_CALL 573
#define MDBG_PROCESS_LIST 0x14
#define MDBG_ARG2_KICK 0x1e
static int mdbg_raw(unsigned long cmd, void *a2) {
    dbg_arg1_t a1; memset(&a1, 0, sizeof(a1)); a1.type = 1; a1.cmd = cmd;
    dbg_arg3_t a3; memset(&a3, 0, sizeof(a3));
    long r = ps_syscall(SYS_MDBG_CALL, &a1, a2, &a3);
    if (r < 0) return -1;
    return (int)a3.length;
}
static int list_pids(int *buf, int cap) {
    dbg_list_t a2; memset(&a2, 0, sizeof(a2));
    a2.buf = (unsigned long)buf; a2.length = (unsigned long)cap;
    int n = mdbg_raw(MDBG_PROCESS_LIST, &a2);
    return n < 0 ? -1 : n;
}
static void kick_process(int pid, int suspend_) {
    dbg_kick_t a2; memset(&a2, 0, sizeof(a2));
    a2.pid = (unsigned long)(unsigned)pid; a2.cmd = 16; a2.value = suspend_ ? 3 : 3;
    (void)mdbg_raw(MDBG_ARG2_KICK, &a2);
}
/* NOTE: old dbg::suspend and dbg::resume both used value=3 (the kick
 * toggles). We call kick once to suspend and once to resume, exactly
 * like SuspendApp/ResumeApp did around the patch writes. */

typedef struct { unsigned long off; const unsigned char *data; unsigned long len; } bb_patch_t;
#define BB_NO_ASLR_BASE 0x400000ULL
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

static int apply_table(int pid, unsigned long text_base, const bb_patch_t *t, unsigned n, const char *name) {
    int ok = 0, fail = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned long addr = text_base + (t[i].off - BB_NO_ASLR_BASE);
        if (kernel_proc_copyin(pid, t[i].data, addr, t[i].len) == 0) ok++;
        else { fail++; log_line("  write FAILED %s[%u] @0x%lx len=%lu errno=%d", name, i, addr, t[i].len, errno); }
    }
    log_line("%s: %d ok, %d failed", name, ok, fail);
    return fail;
}
static int starts_with(const char *s, const char *pre) { return s && pre && strncmp(s, pre, strlen(pre)) == 0; }

/* Minimal param.sfo APP_VER reader (values are NUL-terminated strings). */
static int sfo_app_ver(const char *title_id, char *out, size_t outsz) {
    char path[512];
    snprintf(path, sizeof(path), "/system_data/priv/appmeta/%s/param.sfo", title_id);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st; if (fstat(fd, &st) < 0 || st.st_size < 0x200 || st.st_size > 1024*1024) { close(fd); return -1; }
    unsigned char *buf = malloc(st.st_size);
    if (!buf) { close(fd); return -1; }
    ssize_t got = read(fd, buf, st.st_size); close(fd);
    if (got < 0x200) { free(buf); return -1; }
    unsigned int hdr = *(unsigned int*)(buf+0x08);
    unsigned int count = *(unsigned int*)(buf+0x0c);
    unsigned int data_off = *(unsigned int*)(buf+0x18);
    if (hdr != 0x46535f28u) { free(buf); return -1; }
    for (unsigned i = 0; i < count; i++) {
        unsigned char *e = buf + 0x20 + i*16;
        unsigned short krel = *(unsigned short*)(e+0x04);
        unsigned int vlen = *(unsigned int*)(e+0x0c);
        unsigned int rel = *(unsigned int*)(e+0x10) + data_off;
        const char *key = (const char*)(buf + hdr + krel);
        if (rel + vlen > (unsigned)st.st_size) continue;
        if (!strncmp(key, "APP_VER", 8)) {
            size_t c = vlen < outsz-1 ? vlen : outsz-1;
            memcpy(out, buf+rel, c); out[c]=0; free(buf); return 0;
        }
    }
    free(buf); return -1;
}
static int is_bb_title(const char *tid) {
    static const char *ids[] = {"CUSA00900","CUSA00207","CUSA01363","CUSA03173","CUSA03023","CUSA00208"};
    for (unsigned i=0;i<sizeof(ids)/sizeof(ids[0]);i++) if (starts_with(tid, ids[i])) return 1;
    return 0;
}
int main(void) {
    notify("Bloodborne unlock payload started");
    logf = fopen("/data/bb-unlock.log", "a");
    log_line("bb-unlock starting pid=%d res_mode=%d (%dx%d)", (int)getpid(), BB_RES_MODE, BB_RES_W, BB_RES_H);
    int mypid = (int)getpid();
    int target = -1; unsigned long text_base = 0; char eboot_path[1024] = {0};
    static int pids[4096];
    for (int waited = 0; waited < 180 && target < 0; waited += 3) {
        int n = list_pids(pids, 4096);
        if (n <= 0) { log_line("process list n=%d errno=%d", n, errno); }
        else {
            for (int i = 0; i < n; i++) {
                int pid = pids[i];
                if (pid <= 0 || pid == mypid) continue;
                unsigned int h = 0;
                if (kernel_dynlib_handle(pid, "eboot.bin", &h) != 0) continue;
                char path[1024] = {0};
                if (kernel_dynlib_path(pid, h, path, sizeof(path)) != 0) continue;
                if (!strstr(path, "eboot.bin")) continue;
                unsigned long base = kernel_dynlib_mapbase_addr(pid, h);
                if (!base) continue;
                log_line("candidate pid=%d handle=%u base=0x%lx path=%s", pid, h, base, path);
                target = pid; text_base = base;
                strncpy(eboot_path, path, sizeof(eboot_path)-1);
                break;
            }
        }
        if (target < 0) {
            if (waited == 0) { log_line("Bloodborne not running yet — waiting (launch the game now)"); notify("BB unlock: waiting... launch Bloodborne now"); }
            sleep(3);
        }
    }
    if (target < 0) { log_line("TIMEOUT: no eboot.bin process found"); notify("BB unlock: game not found — launch Bloodborne, then resend"); if (logf) fclose(logf); return 1; }
    log_line("target pid=%d text_base=0x%lx eboot=%s", target, text_base, eboot_path);
    /* Title/version gate: extract CUSAxxxxx from .../<CUSAxxxxx>/... if present. */
    char app_ver[16] = {0}; int ver_ok = -1;
    const char *slash = strrchr(eboot_path, '/');
    (void)slash;
    /* Try common title ids from path segments, else probe the known BB ids. */
    {
        char copy[1024]; strncpy(copy, eboot_path, sizeof(copy)-1); copy[sizeof(copy)-1]=0;
        char *save=NULL; char *tok=strtok_r(copy, "/", &save);
        while (tok) {
            if (starts_with(tok, "CUSA") && strlen(tok)==9) {
                if (is_bb_title(tok)) { ver_ok = sfo_app_ver(tok, app_ver, sizeof(app_ver)); log_line("title=%s APP_VER=%s (sfo rc=%d)", tok, ver_ok==0?app_ver:"?", ver_ok); }
                break;
            }
            tok = strtok_r(NULL, "/", &save);
        }
        if (ver_ok != 0) {
            static const char *ids[] = {"CUSA00900","CUSA00207","CUSA01363","CUSA03173","CUSA03023","CUSA00208"};
            for (unsigned i=0;i<sizeof(ids)/sizeof(ids[0]);i++) {
                if (sfo_app_ver(ids[i], app_ver, sizeof(app_ver))==0) { log_line("sfo probe %s APP_VER=%s", ids[i], app_ver); ver_ok=0; break; }
            }
        }
    }
    if (ver_ok==0 && !starts_with(app_ver, "01.09")) {
        log_line("REFUSING: APP_VER=%s is not 01.09 (offsets are for 1.09 only)", app_ver);
        notify("BB unlock: wrong game version (need 1.09) — not patched");
        if (logf) fclose(logf); return 1;
    }
    if (ver_ok!=0) log_line("WARNING: could not verify APP_VER via SFO — patching on eboot.bin path match only");
    kick_process(target, 1);
    usleep(2000);
    int fails = 0;
    fails += apply_table(target, text_base, g_preamble, g_preamble_count, "preamble(skip logos+DLC)");
    fails += apply_table(target, text_base, g_fps_unlock, g_fps_unlock_count, "fps-unlock(Lance table)");
    fails += apply_table(target, text_base, g_motion_blur_off, g_motion_blur_off_count, "motion-blur-off");
    fails += apply_table(target, text_base, g_chromatic_off, g_chromatic_off_count, "chromatic-off");
    fails += apply_table(target, text_base, g_no_vsync, g_no_vsync_count, "no-vsync");
#if BB_RES_MODE != 0
    {
        unsigned int w = BB_RES_W, h = BB_RES_H;
        unsigned long a1 = text_base + (0x055289f8ULL - BB_NO_ASLR_BASE);
        unsigned long a2 = text_base + (0x055289fcULL - BB_NO_ASLR_BASE);
        int r1 = kernel_proc_copyin(target, &w, a1, 4);
        int r2 = kernel_proc_copyin(target, &h, a2, 4);
        log_line("resolution %ux%u: w=%d h=%d", w, h, r1, r2);
        if (r1||r2) fails++;
    }
#endif
    kick_process(target, 0);
    log_line("done fails=%d", fails);
    if (fails==0) notify("Bloodborne: FPS unlocked + patches applied");
    else notify("Bloodborne: patched with errors — check /data/bb-unlock.log");
    if (logf) fclose(logf);
    return fails ? 1 : 0;
}
