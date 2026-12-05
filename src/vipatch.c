/* VI-Patch Payload -- applies VI-Patch patches to Grand Theft Auto VI (PPSA38500 v01.002.001) without PS Patch System.
 *
 * Patches: 60 FPS, First person (R3 + D-pad Right), No Vignette, No depth of field, No Motion Blur, Skip intro logos, Weather fix.
 *
 * Send it BEFORE starting the game (needed for Skip intro logos). 1.6 stays running (until rest mode / power off):
 * at every GTA VI launch it reads vipatch.txt, checks the original 01.002.001 bytes of every line, writes each patch
 * only if all its lines match (cave code first, the jump into it last) and reads it back. A patch already in place is
 * left alone; anything else is skipped and logged. Sending it again only shows "already running".
 * Log: /data/vi-patch/payload.log
 *
 * 60 FPS here does not need 120 Hz forced: the game's own frame-rate setters are set to 60 (RVA 0x3f73e51, 0x40d2be1),
 * plus the frame-time floor fix. Research: HSgod's ps5-fpsunlocker-gta6 (offsets and how the cap works).
 * Code writes go through the game's page tables and the kernel direct map (code pages are not writable otherwise).
 *
 * FOV (1.6, group on by default): while the game runs and the FOV view cave is in it (payload group "FOV", or an
 * XML FOV / Ultrawide v0.4 entry) it reads /data/vi-patch/fov.txt once a second: fov=<30..400> (third person,
 * percent of tan(FOV/2)); first person comes from the VI-PATCH > Camera > First Person FOV row (fpfov_tick, 0 = Off =
 * game setting only; fov_fp in fov.txt is not read any more). A change is written live as two u32 values
 * (RVA 0xE7C7F80 / 0xE7C7F88), 4 bytes each.
 * The FOV cave (fov\fov.asm) uses the method of Kemerd / VIctory-NVIDIA-RT (GPL-3).
 */
#include <dirent.h>
#include <signal.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/user.h>
#include <sys/mman.h>
#include <ps5/kernel.h>
#include <ps5/klog.h>
#include "colorfilter.h"   /* before patches.h: Color filter types (PR #105, SoftCastleCode) */
#ifdef PRIVATE
#include "patches_private.h"
#else
#include "patches.h"
#endif

#define VERSION   "1.9.4"
#define DIR_      "/data/vi-patch"
#define TITLE     "PPSA38500"
#define LOCK_PORT 47991
#define FPS       60

typedef struct { char pad[45]; char msg[3075]; } notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);
int sceKernelGetAppInfo(pid_t pid, void *info);

static FILE *g_log;
static void lg(const char *fmt, ...) {
    char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    if (g_log) { fprintf(g_log, "%s\n", b); fflush(g_log); }
    klog_printf("[vi-patch] %s\n", b);
}
static void notify(const char *fmt, ...) {
    notify_t n; va_list ap; memset(&n, 0, sizeof n);
    strcpy(n.msg, "VI-Patch: ");
    va_start(ap, fmt); vsnprintf(n.msg + strlen(n.msg), 2000, fmt, ap); va_end(ap);
    lg("NOTE %s", n.msg);
    sceKernelSendNotificationRequest(0, &n, sizeof n, 0);
}

/* ------------------------------------------------------------ game process */
static int title_of(pid_t pid, char out[16]) {
    uint8_t info[0x100]; size_t i, k;
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info)) return -1;
    for (i = 0; i + 9 <= sizeof info; i++) {
        for (k = 0; k < 9; k++) {
            uint8_t c = info[i + k];
            if (k < 4 ? (c < 'A' || c > 'Z') : (c < '0' || c > '9')) break;
        }
        if (k == 9) { memcpy(out, info + i, 9); out[9] = 0; return 0; }
    }
    return -1;
}
static pid_t find_gta(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t sz = 0; uint8_t *buf, *p; pid_t found = -1; char tid[16];
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !(buf = malloc(sz))) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0)) { free(buf); return -1; }
    for (p = buf; p < buf + sz;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0) break;
        p += ki->ki_structsize;
        if (ki->ki_pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9)) continue;
        if (!title_of(ki->ki_pid, tid) && !strcmp(tid, TITLE)) { found = ki->ki_pid; break; }
    }
    free(buf);
    return found;
}
static uint64_t eboot_base(pid_t pid) {
    uint32_t h;
    if (kernel_dynlib_handle(pid, "eboot.bin", &h)) return 0;
    intptr_t b = kernel_dynlib_mapbase_addr(pid, h);
    return b > 0 ? (uint64_t)b : 0;
}

/* ------------------------------------------------------------ physical memory access (page walk + direct map) */
static uint64_t g_dmap, g_cr3;
static uint64_t proc_cr3(pid_t pid) {
    intptr_t proc = kernel_get_proc(pid);
    if (!proc || !KERNEL_OFFSET_VMSPACE_VM_PMAP) return 0;
    uint64_t vms = (uint64_t)kernel_getlong(proc + KERNEL_OFFSET_PROC_P_VMSPACE);
    uint64_t d[2];
    if (!vms || kernel_copyout((intptr_t)(vms + KERNEL_OFFSET_VMSPACE_VM_PMAP + 32), d, sizeof d)) return 0;
    g_dmap = d[0] - d[1];
    return d[1];
}
static uint64_t v2p(uint64_t va, uint64_t *lim) {
    uint64_t e = g_cr3 & 0x000ffffffffff000ull;
    for (int sh = 39; sh >= 12; sh -= 9) {
        e = (uint64_t)kernel_getlong((intptr_t)(g_dmap + e + ((va >> sh) & 0x1ff) * 8));
        if (!(e & 1)) return (uint64_t)-1;
        if ((e & 0x80) || sh == 12) {
            e &= (1ull << 52) - (1ull << sh);
            e |= va & ((1ull << sh) - 1);
            if (lim) *lim = (e | ((1ull << sh) - 1)) + 1;
            return e;
        }
        e &= 0x000ffffffffff000ull;
    }
    return (uint64_t)-1;
}
static int phys_rw(uint64_t va, void *buf, size_t len, int wr) {
    uint8_t *p = buf;
    while (len) {
        uint64_t lim = 0, pa = v2p(va, &lim);
        if (pa == (uint64_t)-1) return -1;
        size_t c = (size_t)(lim - pa); if (c > len) c = len;
        if (!c || lim <= pa) return -1;                       /* odd page entry: never loop forever */
        int r = wr ? kernel_copyin(p, (intptr_t)(g_dmap + pa), c) : kernel_copyout((intptr_t)(g_dmap + pa), p, c);
        if (r) return -1;
        va += c; p += c; len -= c;
    }
    return 0;
}

/* ------------------------------------------------------------ config: /data/vi-patch/vipatch.txt */
#define CFG DIR_ "/vipatch.txt"
static int g_on[32];
static void load_config(int n) {
    for (int i = 0; i < n; i++) g_on[i] = GROUPS[i].def;
    FILE *f = fopen(CFG, "r");
    if (!f) {
        f = fopen(CFG, "w");
        if (f) {
            fprintf(f, "# VI-Patch Payload " VERSION ": 1 = on, 0 = off. Edit over FTP; it is read again\n"
                       "# every time GTA VI starts (the payload stays running until rest mode / power off).\n"
                       "# 1080p = render at 1080p instead of 1440p (use with 60 FPS for a steadier frame rate).\n"
                       "# 40 FPS needs 120 Hz output (the 120 Hz switch does it; on a 60 Hz TV it gives 20).\n"
                       "# Use 60 FPS OR 40 FPS, not both.\n"
                       "# 120 Hz = the payload switches the video output to 120 Hz itself (no PS Patch System needed; the display must support it).\n"
                       "# First person: R3 + D-pad Right. No clothing: R3 + D-pad Down. Freecam: R3 + D-pad Left.\n"
                       "# Radio: L3 + D-pad Right/Left = next/previous song on Custom. In the wheel on Custom: R2 / L2 = next/previous song, L3 = next folder (subfolders of radio/).\n"
                       "# Gyro aim: VI-PATCH tab > Camera > Gyro Aim (hold L2 on foot, turn the controller); more in gyro.txt.\n"
                       "# FOV: field of view from fov.txt (third person, fov=150), changed live while you play.\n"
                       "# Radio: music in /data/vi-patch/radio or USB:/radio plays on the Custom station of the radio wheel.\n"
                       "# Color filter: Color Filter and Filter Strength rows in the VI-PATCH tab (colorfilter.txt).\n\n");
            for (int i = 0; i < n; i++) fprintf(f, "%s=%d\n", GROUPS[i].name, GROUPS[i].def);
            fclose(f);
        }
        lg("no config: wrote defaults to " CFG);
        return;
    }
    char b[256]; int seen[32] = {0}, lastnl = 1;
    while (fgets(b, sizeof b, f)) {
        size_t bl = strlen(b); lastnl = bl && b[bl - 1] == '\n';
        char *eq = strchr(b, '=');
        if (b[0] == '#' || !eq) continue;
        *eq = 0;
        char *k = b, *e = eq - 1;
        while (*k == ' ' || *k == '\t') k++;
        while (e >= k && (*e == ' ' || *e == '\t')) *e-- = 0;
        int i;
        if (!strcasecmp(k, "No Dynamic Gradient")) k = "No Dark Edges";   /* old name from 1.6 test builds */
        for (i = 0; i < n; i++) if (!strcasecmp(k, GROUPS[i].name)) { g_on[i] = atoi(eq + 1) != 0; seen[i] = 1; break; }
        if (i == n) lg("config: unknown patch '%s'", k);
    }
    fclose(f);
    /* a newer payload has patches the file does not list yet: add them with their default */
    for (int i = 0; i < n; i++) {
        if (seen[i]) continue;
        if ((f = fopen(CFG, "a"))) {
            if (!lastnl) { fputc('\n', f); lastnl = 1; }
            fprintf(f, "%s=%d\n", GROUPS[i].name, GROUPS[i].def);
            fclose(f);
        }
        lg("config: added new patch line '%s=%d'", GROUPS[i].name, GROUPS[i].def);
    }
}

/* ------------------------------------------------------------ patching */
static int hexb(const char *h, uint8_t *o, int max) {
    int n = 0; unsigned v;
    while (h[0] && h[1] && n < max && sscanf(h, "%2x", &v) == 1) { o[n++] = (uint8_t)v; h += 2; }
    return n;
}
enum { S_ORIG, S_DONE, S_MIXED, S_FAIL };
static int group_state(uint64_t base, const struct pgroup *g) {
    int orig = 0, done = 0;
    for (int i = 0; i < g->n; i++) {
        static uint8_t cur[2048], o[2048], nw[2048];
        const struct pline *l = &g->l[i];
        hexb(l->orig, o, sizeof o); hexb(l->new_, nw, sizeof nw);
        if (phys_rw(base + l->rva, cur, l->n, 0)) return S_FAIL;
        if (!memcmp(cur, o, l->n)) orig++;
        else if (!memcmp(cur, nw, l->n)) done++;
    }
    return orig == g->n ? S_ORIG : done == g->n ? S_DONE : S_MIXED;
}
static int apply_group(uint64_t base, const struct pgroup *g) {
    for (int i = 0; i < g->n; i++) {           /* table order: caves first, then the jumps into them */
        static uint8_t nw[2048], chk[2048];
        const struct pline *l = &g->l[i];
        hexb(l->new_, nw, sizeof nw);
        if (phys_rw(base + l->rva, nw, l->n, 1) || phys_rw(base + l->rva, chk, l->n, 0) || memcmp(chk, nw, l->n)) {
            lg("  %s: write at rva %x FAILED", g->name, l->rva);
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------ FOV: /data/vi-patch/fov.txt, applied live */
#define FOVCFG   DIR_ "/fov.txt"
#define FOV_S    0xe7c7f80u     /* u32 percent, third person (0 = not set) */
#define FOV_SFP  0xe7c7f88u     /* u32 percent, first person */
#define FOV_MIN  30
#define FOV_MAX  400
static int keyis(const char *k, const char *w) {   /* case-insensitive prefix match (no strncasecmp import) */
    for (; *w; k++, w++) {
        char c = *k; if (c >= 'A' && c <= 'Z') c |= 0x20;   /* fold letters only ('_' | 0x20 broke "fov_fp") */
        if (c != *w) return 0;
    }
    return *k == '=' || *k == ' ' || *k == '	';              /* whole word: "fov" must not match "fov_fp" */
}
static int fov_clamp(int v) { return v < FOV_MIN ? FOV_MIN : v > FOV_MAX ? FOV_MAX : v; }
/* first-person percent for S+8, set by the VI-PATCH > Camera > "First Person FOV" row (fpfov_tick, FP-FOV-ROW.md).
   100 = neutral: the cave leaves the game's own first-person FOV (Settings > Camera > First Person) as it is. */
static int g_fp_pct = 100;
static int fov_read(int *tp, int *fp) {
    FILE *f = fopen(FOVCFG, "r");
    if (!f) {
        if ((f = fopen(FOVCFG, "w"))) {
            fprintf(f, "# VI-Patch third person FOV: percent of the normal view (100 = game), 30 to 400.\n"
                       "# Save the file and the view changes within about a second while you play.\n"
                       "# 100 = 80 deg wide, 120 = 90, 150 = 103, 200 = 118, 300 = 137, 400 = 147.\n"
                       "# First person FOV: the game's own slider (Settings > Camera > First Person), and on top of it\n"
                       "# Settings > VI-PATCH > Camera > First Person FOV (wider range).\n"
                       "fov=100\n");
            fclose(f);
        }
        *tp = 100; *fp = fov_clamp(g_fp_pct);
        return 0;
    }
    char b[128]; int t = -1, p = -1;
    while (fgets(b, sizeof b, f)) {
        char *k = b; while (*k == ' ' || *k == '\t') k++;
        if (*k == '#') continue;
        if (keyis(k, "fov") && strchr(k, '=')) t = atoi(strchr(k, '=') + 1);
    }
    fclose(f);
    if (t <= 0) t = 100;
    p = g_fp_pct;                    /* first person: the VI-PATCH row on top of the game's own FOV slider; 100 (row Off) = cave neutral */
    *tp = fov_clamp(t); *fp = fov_clamp(p);
    return 0;
}
static int g_cave, g_game, g_mem_t, g_mem_p;   /* g_mem = last value written to the game (0 = none) */
static pid_t g_pid; static uint64_t g_base;
static int fov_write(int t, int p) {               /* two u32 writes + read back; 0 = ok */
    uint32_t vt = (uint32_t)t, vp = (uint32_t)p, ct = 0, cp = 0;
    if (!g_cave) return -1;
    int r = phys_rw(g_base + FOV_S, &vt, 4, 1) | phys_rw(g_base + FOV_SFP, &vp, 4, 1);
    phys_rw(g_base + FOV_S, &ct, 4, 0); phys_rw(g_base + FOV_SFP, &cp, 4, 0);
    if (r || ct != vt || cp != vp) { lg("FOV: write FAILED (rc %d, read back %u/%u)", r, ct, cp); return -1; }
    g_mem_t = t; g_mem_p = p;
    return 0;
}
static int64_t now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------ own memory block (src/caves.map zone "own")
   The eboot caves are full, so mods that only the payload installs live in a block mapped into the game right after
   the eboot image: RVA 0xE800000 (nothing is mapped from 0xE7C8000 to 0x10000000), in rel32 reach of every hook site,
   so caves keep their 5-byte jmps. The game makes it itself: a one-shot loader (asm/ownload.asm) on the CPad::Update
   site calls the game's own libkernel mmap (MAP_FIXED | MAP_EXCL, RWX) from the pad thread, then the site is put
   back. Then every page is written once so phys_rw finds it.
   Console, 2026-12-02: a block made by ptrace from a stopped game thread worked, but the next
   save load never finished (black screen), with or without the block kept: the hijacked thread was left broken.
   Made once the game has finished starting (own_tick: timecycle modifier table loaded and stable, i.e. main menu).
   A payload sent again while the game runs finds the block and keeps it. */
#define OWN_RVA   0xE800000u
#define OWN_SZ    0x40000u
#define OL_CAVE   0x8F69380u                  /* asm/ownload.asm (outside LPZ Framegen's 0x8F6A600..0x8F6BD31) */
#define OL_SITE   0x8412402u                  /* CPad::Update after scePadReadState (the Gyro aim site) */
#define OL_S      0xE7C5500u                  /* {u64 mmap, u32 req, u32 prot, u64 result} */
static const char OL_HEX[] = "5051b801000000b903000000f00fb10d74c185055958755b50515256574150415141524153554889e54883e4f0488d3d4c6c8905be000004008b154dc18505b9125000004983c8ff4531c9ff152fc1850548890538c18505c70526c18505020000004889ec5d415b415a415941585f5e5a595883bbb005000000e90a904aff";
static const uint8_t OL_ORIG[7] = { 0x83, 0xbb, 0xb0, 0x05, 0x00, 0x00, 0x00 };   /* cmp dword [rbx+0x5b0], 0 */
static int g_own;                             /* 1 = the block is in this game process */
static int g_own_pending;                     /* 1 = not made yet: own_tick waits for the game to finish starting */
/* one call fn(OWN, OWN_SZ, prot, flags, -1, 0) through the loader on the pad thread (fn = mmap, or the exec test);
   0 = the game ran it (*res = rax), -1 = not run */
static int own_load(uint64_t base, uint64_t mm, uint32_t prot, uint64_t *res) {
    uint8_t cave[sizeof OL_HEX / 2], cur[sizeof cave], site[7];
    int n = hexb(OL_HEX, cave, sizeof cave);
    if (phys_rw(base + OL_SITE, site, 7, 0) || memcmp(site, OL_ORIG, 7)) {
        lg("Own block: pad site %x is not original (an older Gyro aim or another tool): no block", OL_SITE); return -1;
    }
    if (phys_rw(base + OL_CAVE, cur, (size_t)n, 0)) return -1;
    for (int i = 0; i < n; i++) if (cur[i] && cur[i] != cave[i]) { lg("Own block: loader cave %x not free", OL_CAVE); return -1; }
    struct { uint64_t fn; uint32_t req, prot; uint64_t res; } st = { mm, 0, prot, 0 };
    uint32_t req = 1;
    uint8_t jmp[7] = { 0xe9, 0, 0, 0, 0, 0x90, 0x90 }; int32_t rel = (int32_t)(OL_CAVE - (OL_SITE + 5)); memcpy(jmp + 1, &rel, 4);
    if (phys_rw(base + OL_CAVE, cave, (size_t)n, 1) || phys_rw(base + OL_S, &st, sizeof st, 1) ||
        phys_rw(base + OL_S + 8, &req, 4, 1) || phys_rw(base + OL_SITE, jmp, 7, 1)) {
        phys_rw(base + OL_SITE, (void *)OL_ORIG, 7, 1); lg("Own block: loader write failed"); return -1;
    }
    int64_t t0 = now_ms();
    while (now_ms() - t0 < 5000 && !phys_rw(base + OL_S + 8, &req, 4, 0) && req != 2) usleep(10000);
    phys_rw(base + OL_SITE, (void *)OL_ORIG, 7, 1);           /* site back; let threads already inside get out */
    usleep(100000);
    if (phys_rw(base + OL_S + 8, &req, 4, 0)) return -1;
    if (req == 1) { uint32_t z = 0; phys_rw(base + OL_S + 8, &z, 4, 1); }
    if (req != 2) { lg("Own block: the pad thread did not run the loader (state %u, %lld ms)", req, (long long)(now_ms() - t0)); return -1; }
    phys_rw(base + OL_S + 16, res, 8, 0);
    lg("Own block: pad thread called %llx (prot %u) -> %llx (%lld ms)", (unsigned long long)mm, prot, (unsigned long long)*res, (long long)(now_ms() - t0));
    return 0;
}
/* 1 = block ready, 0 = not (mods in it are skipped), -1 = libkernel not loaded yet (try again) */
static int own_ensure(pid_t pid, uint64_t base) {
    static uint8_t page[0x4000];
    uint64_t blk = base + OWN_RVA, mm = 0, r = (uint64_t)-1;
    g_own = 0;
    /* an earlier payload run made it: every page of the block is present (written once at creation). Checked with the
       page walk: kernel_proc_copyout also "succeeds" on an unmapped address (console, 2026-12-02). */
    int present = 1; uint8_t b;
    for (uint64_t o = 0; o < OWN_SZ && present; o += sizeof page) present = !phys_rw(blk + o, &b, 1, 0);
    if (present) {
        int mp = kernel_mprotect(pid, (intptr_t)blk, OWN_SZ, PROT_READ | PROT_WRITE | PROT_EXEC);
        lg("Own block: already in the game at %llx (mprotect %d)", (unsigned long long)blk, mp);
        return g_own = 1;                         /* made RWX by the game's mmap: mprotect is only a second hand */
    }
    static const char *const kl[] = { "libkernel.sprx", "libkernel_web.sprx", "libkernel_sys.sprx" };
    uint32_t h;
    for (int i = 0; i < 3 && !mm; i++) if (!kernel_dynlib_handle(pid, kl[i], &h) && h) mm = (uint64_t)kernel_dynlib_dlsym(pid, h, "mmap");
    if (!mm || (int64_t)mm < 0) return -1;
    if (own_load(base, mm, PROT_READ | PROT_WRITE | PROT_EXEC, &r)) return 0;
    if (r != blk) {                                /* RWX refused: RW, then kernel_mprotect */
        lg("Own block: RWX mmap refused (%llx): RW + kernel_mprotect", (unsigned long long)r);
        if (own_load(base, mm, PROT_READ | PROT_WRITE, &r)) return 0;
    }
    if (r != blk) { lg("Own block: mmap at %llx gave %llx: mods in the block are off", (unsigned long long)blk, (unsigned long long)r); return 0; }
    int mp = kernel_mprotect(pid, (intptr_t)blk, OWN_SZ, PROT_READ | PROT_WRITE | PROT_EXEC);   /* always: RWX from mmap may not be executable */
    int wr = 0;
    memset(page, 0, sizeof page);
    for (uint64_t o = 0; o < OWN_SZ; o += sizeof page) wr |= kernel_proc_copyin(pid, page, (intptr_t)(blk + o), sizeof page);
    uint32_t chk = 1;
    int pr = phys_rw(blk + OWN_SZ - 4, &chk, 4, 0);
    lg("Own block: %llx..%llx (RVA %x), mprotect %d, touch %d, phys_rw %d", (unsigned long long)blk,
       (unsigned long long)(blk + OWN_SZ), OWN_RVA, mp, wr, pr);
    if (mp || wr || pr || chk) return 0;
    /* exec test: the pad thread runs a stub from the block (mov eax, MAGIC; lock inc dword [counter]; ret) before any
       mod is put there. A crash right after "exec test" in the log = the block's pages are not executable. */
    static const uint8_t T[] = { 0xb8, 0x32, 0x50, 0x49, 0x56, 0xf0, 0xff, 0x05, 0xf4, 0x00, 0x00, 0x00, 0xc3 };
    uint64_t ta = blk + OWN_SZ - 0x1000, tr = 0; uint32_t cnt = 0;
    if (phys_rw(ta, (void *)T, sizeof T, 1)) return 0;
    lg("Own block: exec test at %llx...", (unsigned long long)ta);
    if (own_load(base, ta, 0, &tr) || phys_rw(ta + 0x100, &cnt, 4, 0) || (uint32_t)tr != 0x56495032u || cnt != 1) {
        lg("Own block: exec test FAILED (rax %llx, counter %u): mods in the block are off", (unsigned long long)tr, cnt); return 0;
    }
    lg("Own block: exec test OK (code in the block runs on the pad thread)");
    return g_own = 1;
}
static int in_own(const struct pgroup *g) {
    for (int i = 0; i < g->n; i++) if (g->l[i].rva >= OWN_RVA && g->l[i].rva < OWN_RVA + OWN_SZ) return 1;
    return 0;
}

/* Settings > Camera > VI-Patch > "Third Person Field of View" (our own menu row, group Unlock hidden settings):
   value v 0..74 -> 30 + 5*v percent (14 = 100 %). While the row is in the game it drives the FOV, fov.txt is ignored. */
static uint32_t g_own_last = 0xffffffffu;
/* The game does not keep this (PC) field on PS5: at every launch it comes back as the stock value 2.
   So the payload keeps the slider value in /data/vi-patch/fovrow.txt and puts it back (14 = 100 % the first time). */
static uint32_t fovrow_saved(void) {
    FILE *m = fopen(DIR_ "/fovrow.txt", "r"); int s = 14;
    if (m) { if (fscanf(m, "%d", &s) != 1) s = 14; fclose(m); }
    return s < 0 || s > (int)OWN_FOV_MAX ? 14u : (uint32_t)s;
}
static void fovrow_save(uint32_t s) { FILE *m = fopen(DIR_ "/fovrow.txt", "w"); if (m) { fprintf(m, "%u\n", s); fclose(m); } }
__attribute__((unused)) static int ownrows_tick(void) {
    uint32_t w = 0, v = 0; uint64_t p = 0, obj = 0;
    if (!g_game || !g_cave) return 0;
    if (phys_rw(g_base + OWN_FOV_TITLE_RVA, &w, 4, 0) || w != OWN_FOV_TITLE) return 0;
    if (phys_rw(g_base + 0xE76F510u, &p, 8, 0) || !p || phys_rw(p + 8, &obj, 8, 0) || !obj) return 0;
    if (phys_rw(obj + OWN_FOV_FIELD, &v, 4, 0)) return 0;
    uint32_t s = fovrow_saved();
    if (v == 2 && s != 2) {                              /* stock value from the game: restore the player's value */
        if (!phys_rw(obj + OWN_FOV_FIELD, &s, 4, 1)) { v = s; if (g_own_last == 0xffffffffu) lg("FOV row: restored %u", s); }
    }
    if (v > OWN_FOV_MAX) return 0;
    if (v != g_own_last) {
        uint32_t pct = 30 + 5 * v;
        if (!phys_rw(g_base + FOV_S, &pct, 4, 1)) {
            if (g_own_last != 0xffffffffu) notify("FOV %u%%", pct);
            g_own_last = v; g_mem_t = (int)pct; lg("FOV: menu row %u -> third person %u%%", v, pct);
            if (v != s) fovrow_save(v);
        }
    }
    return 1;
}
#define RQ_WEATHER 0xE7C7F20u
#define RQ_TIME    0xE7C7F24u
#define RQ_SEASON  0xE7C7F28u
#define RQ_CYCLE   0xE7C7F2Cu
#define WFIX_KEY   0xE7C7F00u          /* Weather fix 3.3 state: key byte 0 = re-apply the chapter season next tick */
#define W_         0xD796A00u

static uint64_t settings_obj(void) {
    uint64_t p = 0, o = 0;
    if (phys_rw(g_base + 0xE76F510u, &p, 8, 0) || !p || phys_rw(p + 8, &o, 8, 0)) return 0;
    return o;
}
static int file_exists(const char *f) { FILE *x = fopen(f, "r"); if (x) fclose(x); return x != 0; }
static void file_touch(const char *f) { FILE *x = fopen(f, "w"); if (x) fclose(x); }
static int row_here(uint32_t rva, uint32_t key) { uint32_t w = 0; return !phys_rw(g_base + rva, &w, 4, 0) && w == key; }
static int vireq_here(void) {                                     /* site 0x151BF2C = e9 <rel32 to 0x8F69400> */
    uint8_t b[5] = {0}; int32_t rel = 0x8F69400 - (0x151BF2C + 5);
    return !phys_rw(g_base + 0x151BF2Cu, b, 5, 0) && b[0] == 0xE9 && !memcmp(b + 1, &rel, 4);
}
static void rq(uint32_t rva, uint32_t v) { phys_rw(g_base + rva, &v, 4, 1); }
/* first run: the donor fields hold stock values of other settings (0xC60 = 30, 0x854 = ?), so start at 0 once */
static uint32_t field_u32(uint64_t obj, uint32_t off, const char *init, uint32_t max) {
    uint32_t v = 0;
    if (!file_exists(init)) { phys_rw(obj + off, &v, 4, 1); file_touch(init); return 0; }
    phys_rw(obj + off, &v, 4, 0);
    if (v > max) { v = max; phys_rw(obj + off, &v, 4, 1); }   /* the slider has no upper limit of its own: snap it back */
    return v;
}

/* ---- Weather: 0 normal, 1..13 (see VIP_WEATHER_DESC) */
static const char *WXN[17] = { "am_sunny", "am_clear", "am_scattered_clouds", "am_clouds", "am_overcast", "am_haze",
    "am_misty", "am_fog", "am_drizzle", "am_shower", "am_rain", "am_heavyrain", "am_thunder_storm",
    "am_tropical_storm", "am_hurricane", "hail", "sandstorm" };
static const uint8_t WXI[17] = { 0x15, 0x13, 0x1a, 0x1b, 0x1f, 0x20, 0x16, 0x18, 0x28, 0x25, 0x24, 0x23, 0x2b, 0x2c, 0x2d, 0x0d, 0x0e };
static uint32_t joaat_l(const char *s) { uint32_t h = 0; for (; *s; s++) { h += (uint8_t)*s; h += h << 10; h ^= h >> 6; } h += h << 3; h ^= h >> 11; return h + (h << 15); }
static int wx_index(int v) {
    uint32_t n = 0, h = joaat_l(WXN[v - 1]), x = 0; uint64_t arr = 0;
    if (!phys_rw(g_base + W_, &n, 4, 0) && !phys_rw(g_base + W_ + 0x38, &arr, 8, 0) && arr && n && n < 1024)
        for (uint32_t i = 0; i < n; i++) if (!phys_rw(arr + (uint64_t)i * 0x38, &x, 4, 0) && x == h) return (int)i;
    return WXI[v - 1] < n ? WXI[v - 1] : -1;
}
static uint32_t g_wx_last = 0; static int64_t g_wx_next = 0;
static void wx_tick(uint64_t obj) {
    float f = 0;
    if (!row_here(WXROW_TITLE_RVA, WXROW_TITLE)) return;
    if (!file_exists("/data/vi-patch/wxrow.init")) { phys_rw(obj + WXROW_FIELD, &f, 4, 1); file_touch("/data/vi-patch/wxrow.init"); }
    if (phys_rw(obj + WXROW_FIELD, &f, 4, 0)) return;
    uint32_t v = f < 0.5f ? 0 : f > 16.5f ? 17 : (uint32_t)(f + 0.5f);
    if (v == 0) { if (g_wx_last) { rq(RQ_WEATHER, 0xFFFFFFFFu); lg("Weather row: released"); } g_wx_last = 0; return; }
    int idx = wx_index((int)v); if (idx < 0) return;
    int32_t p = -1; phys_rw(g_base + W_ + 0x34C, &p, 4, 0);
    if (v != g_wx_last || (p != idx && now_ms() >= g_wx_next)) {  /* new value, or a mission took it: ask again (max every 2 s) */
        rq(RQ_WEATHER, (uint32_t)idx + 1); g_wx_next = now_ms() + 2000;
        if (v != g_wx_last) lg("Weather row: %u -> type %d (request)", v, idx);
    }
    g_wx_last = v;
}

/* ---- Time of Day: 0 off, 1..24 = hour (24 = 00:00). Set once per change; the clock keeps running. */
static uint32_t g_td_last = 0;
static void td_tick(uint64_t obj) {
    if (!row_here(TDROW_TITLE_RVA, TDROW_TITLE)) return;
    uint32_t v = field_u32(obj, TDROW_FIELD, "/data/vi-patch/tdrow.init", 24);
    if (v > 24) v = 24;
    if (v && v != g_td_last) { uint32_t h = v % 24; rq(RQ_TIME, h + 1); lg("Time row: %02u:00 (request)", h); }
    g_td_last = v;
}

/* ---- Season: 0 game (Weather fix), 1 winter, 2 spring, 3 summer, 4 autumn. Held: re-asked when the active pair differs. */
static const uint32_t SN_SET[4] = { 0x3EAC282Au, 0x6A4FDBC9u, 0x91F6D955u, 0x6C51F409u };
static const uint32_t SN_CYC[4] = { 0xD74C17E3u, 0x6F9D6D8Au, 0xE402EEEAu, 0xB0F34E0Cu };   /* chapter cycles (Weather fix table) */
static int season_active(uint32_t *set, uint32_t *cyc) {          /* sets[[0xD7970C8]].hash / .subs[[0xD7970CC]].hash */
    uint64_t sets = 0, subs = 0; uint32_t si = 0, ci = 0; uint16_t ns = 0, nc = 0;
    if (phys_rw(g_base + 0xD7970B8u, &sets, 8, 0) || !sets || phys_rw(g_base + 0xD7970C0u, &ns, 2, 0) ||
        phys_rw(g_base + 0xD7970C8u, &si, 4, 0) || phys_rw(g_base + 0xD7970CCu, &ci, 4, 0) || si >= ns) return 0;
    if (phys_rw(sets + si * 0x18ull, set, 4, 0) || phys_rw(sets + si * 0x18ull + 8, &subs, 8, 0) ||
        phys_rw(sets + si * 0x18ull + 0x10, &nc, 2, 0) || !subs || ci >= nc) return 0;
    return !phys_rw(subs + ci * 0x28ull, cyc, 4, 0);
}
static uint32_t g_sn_last = 0, g_sn_save_set = 0, g_sn_save_cyc = 0; static int64_t g_sn_next = 0;
__attribute__((unused)) static void sn_tick(uint64_t obj, int weatherfix_on) {
    if (!row_here(SNROW_TITLE_RVA, SNROW_TITLE)) return;
    uint32_t v = field_u32(obj, SNROW_FIELD, "/data/vi-patch/snrow.init", 4), s = 0, c = 0;
    if (v > 4) v = 4;
    int have = season_active(&s, &c);
    if (v == 0) {
        if (g_sn_last) {                                            /* release */
            if (weatherfix_on) { uint8_t z = 0; phys_rw(g_base + WFIX_KEY, &z, 1, 1); lg("Season row: back to the Weather fix"); }
            else if (g_sn_save_set) { rq(RQ_CYCLE, g_sn_save_cyc); rq(RQ_SEASON, g_sn_save_set); lg("Season row: back to %08x/%08x", g_sn_save_set, g_sn_save_cyc); }
        }
        g_sn_last = 0; return;
    }
    if (!g_sn_last && have) { g_sn_save_set = s; g_sn_save_cyc = c; }   /* what to restore without the Weather fix */
    uint32_t ws = SN_SET[v - 1], wc = SN_CYC[v - 1];
    if (v != g_sn_last || (have && c != wc && now_ms() >= g_sn_next)) {
        rq(RQ_CYCLE, wc); rq(RQ_SEASON, ws); g_sn_next = now_ms() + 5000;   /* cycle first, set hash last (the trigger) */
        if (v != g_sn_last) lg("Season row: %u -> %08x/%08x (request)", v, ws, wc);
    }
    g_sn_last = v;
}

/* Weather / Time of Day are NOT kept between launches (user 2026-11-29). Their donor fields are real game settings the
   game saves itself, so at every launch: clear them, and for 2 minutes clear them again if the game's saved value comes back. */
static int64_t g_rows_t0; static uint32_t g_td0; static float g_wx0; static int g_rows_reset;
static void rows_reset(uint64_t obj) {
    int64_t t = now_ms(); uint32_t z = 0; float fz = 0, f = 0; uint32_t v = 0;
    if (!g_rows_reset) {
        g_rows_reset = 1; g_rows_t0 = t;
        if (row_here(TDROW_TITLE_RVA, TDROW_TITLE) && !phys_rw(obj + TDROW_FIELD, &g_td0, 4, 0) && g_td0) { phys_rw(obj + TDROW_FIELD, &z, 4, 1); lg("Time row: saved value %u cleared", g_td0); }
        if (row_here(WXROW_TITLE_RVA, WXROW_TITLE) && !phys_rw(obj + WXROW_FIELD, &g_wx0, 4, 0) && g_wx0 >= 0.5f) { phys_rw(obj + WXROW_FIELD, &fz, 4, 1); lg("Weather row: saved value cleared"); }
        return;
    }
    if (t - g_rows_t0 > 120000) return;
    if (g_td0 && row_here(TDROW_TITLE_RVA, TDROW_TITLE) && !phys_rw(obj + TDROW_FIELD, &v, 4, 0) && v == g_td0) phys_rw(obj + TDROW_FIELD, &z, 4, 1);
    if (g_wx0 >= 0.5f && row_here(WXROW_TITLE_RVA, WXROW_TITLE) && !phys_rw(obj + WXROW_FIELD, &f, 4, 0) && f == g_wx0) phys_rw(obj + WXROW_FIELD, &fz, 4, 1);
}
static void vip_rows_tick(int weatherfix_on) {
    uint64_t obj;
    if (!g_game || !vireq_here() || !(obj = settings_obj())) return;
    rows_reset(obj);
    wx_tick(obj); td_tick(obj); (void)weatherfix_on;   /* Season row removed (user 2026-11-29) */
}

static int code_is(uint32_t rva, const char *hex) {       /* bytes at rva == hex ? */
    uint8_t want[16], cur[16]; int n = (int)strlen(hex) / 2;
    hexb(hex, want, sizeof want);
    return n <= 16 && !phys_rw(g_base + rva, cur, n, 0) && !memcmp(cur, want, n);
}
/* ---- VI-PATCH tab ON/OFF rows (own rows, OWNTAB.md W3): value byte in our bss, the game never saves it.
   First sight: the row shows the patch's current state (vipatch.txt). Then a change of the row switches the patch live,
   with live-safe writes: No Vignette = one byte per site (jne -> jno, same target), No Dark Edges = load addresses only. */
struct vtog { uint32_t title_rva; const char *key; uint32_t val_rva; const struct pline *l; int n; const struct pline *alt; int altn; const char *name; int cfg; };
static const struct vtog TOG[] = {
    { OWNTOG_TITLE_0, "vip_no_vignette",   OWNTOG_VAL_0, g3, 2, g3_xml, 2, "No Vignette", 0 },
    { OWNTOG_TITLE_1, "vip_no_dark_edges", OWNTOG_VAL_1, gD, 5, NULL, 0, "No Dark Edges", 0 },
    { OWNTOG_TITLE_2, "vip_no_dof",        OWNTOG_VAL_2, g4, 1, NULL, 0, "No depth of field", 0 },
    { OWNTOG_TITLE_3, "vip_no_lens_flare", OWNTOG_VAL_3, gL, 3, NULL, 0, "No lens flare", 0 },
    { OWNTOG_TITLE_4, "vip_uncensored",    OWNTOG_VAL_4, gU, 1, NULL, 0, "Uncensored", 0 },
    { OWNTOG_TITLE_7, "vip_no_motion_blur", OWNTOG_VAL_7, gMB, 2, NULL, 0, "No Motion Blur", 0 },
    { OWNTOG_TITLE_8, "vip_no_bloom",       OWNTOG_VAL_8, gNB, 2, NULL, 0, "No Bloom", 0 },
    { OWNTOG_TITLE_17, "vip_no_cam_shake",  OWNTOG_VAL_17, gCS, 3, NULL, 0, "No Camera Shake", 0 },
    { OWNTOG_TITLE_11, "vip_gyro",         OWNTOG_VAL_11, gGY + 1, 5, NULL, 0, "Gyro aim", 0 },   /* code + site only (constants: gy_tick) */
    { OWNTOG_TITLE_21, "vip_gore_dead",    OWNTOG_VAL_21, gGD, 1, NULL, 0, "Gore dead bodies", 0 },   /* 1.9.4, GORE.md */
    { OWNTOG_TITLE_6, "vip_skip_logos",    OWNTOG_VAL_6, g5, 2, NULL, 0, "Skip intro logos", 1 },   /* start only: saved to vipatch.txt */
};
#define NTOG (int)(sizeof TOG / sizeof TOG[0])
static int g_tog_last[16] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
static int lines_state(const struct pline *l, int n) { struct pgroup g = { "", 0, n, l }; return group_state(g_base, &g); }
static int lines_write(const struct pline *l, int n, int on) {
    static uint8_t b[2048], c[2048];             /* as apply_group: gyro code lines are 512 B (256 corrupted them) */
    for (int k = 0; k < n; k++) if (l[k].n > (int)sizeof b) return -1;   /* nothing written if a line can't fit */
    for (int k = 0; k < n; k++) {
        int i = on ? k : n - 1 - k;              /* on: caves/data first, jump last; off: jump back first */
        hexb(on ? l[i].new_ : l[i].orig, b, sizeof b);
        if (phys_rw(g_base + l[i].rva, b, l[i].n, 1) || phys_rw(g_base + l[i].rva, c, l[i].n, 0) || memcmp(b, c, l[i].n)) return -1;
    }
    return 0;
}
static int cfg_index(const char *name) { for (int i = 0; i < (int)(sizeof GROUPS / sizeof GROUPS[0]); i++) if (!strcmp(GROUPS[i].name, name)) return i; return -1; }
static int nocase_n(const char *a, const char *b, size_t n) {   /* no strncasecmp import on the PS5 */
    for (size_t i = 0; i < n; i++) { char x = a[i], y = b[i]; if (x >= 'A' && x <= 'Z') x |= 0x20; if (y >= 'A' && y <= 'Z') y |= 0x20; if (x != y || !x) return 0; }
    return 1;
}
/* rewrite one "name=v" line of vipatch.txt (the payload's own file; other lines are copied as they are) */
static int cfg_set(const char *name, int v) {
    static char in[16384], out[17000]; size_t n = 0, o = 0; int found = 0;
    FILE *f = fopen(CFG, "r");
    if (f) { n = fread(in, 1, sizeof in - 1, f); fclose(f); }
    in[n] = 0;
    for (char *l = in; *l; ) {
        char *e = strchr(l, '\n'); size_t len = e ? (size_t)(e - l) + 1 : strlen(l);
        char *k = l; while (*k == ' ' || *k == '\t') k++;
        size_t nl = strlen(name);
        if (*k != '#' && nocase_n(k, name, nl)) {
            char *q = k + nl; while (*q == ' ' || *q == '\t') q++;
            if (*q == '=') { o += (size_t)snprintf(out + o, sizeof out - o, "%s=%d\n", name, v); found = 1; l += len; continue; }
        }
        if (o + len < sizeof out) { memcpy(out + o, l, len); o += len; }
        l += len;
    }
    if (!found) { if (o && out[o - 1] != '\n') out[o++] = '\n'; o += (size_t)snprintf(out + o, sizeof out - o, "%s=%d\n", name, v); }
    if (!(f = fopen(CFG, "w"))) return -1;
    fwrite(out, 1, o, f); fclose(f);
    return 0;
}
/* No Bloom and No lens flare share gL's line 3 (0xa727e9, forces the modifier slot's apply path). It stays in while
   either of the two is on and goes back only when both are off. */
static int nb_force(int want) {
    const struct pline *f = &gL[2];
    int fst = lines_state(f, 1);
    if (want) return fst == S_DONE ? 0 : fst == S_ORIG ? lines_write(f, 1, 1) : -1;
    int keep = lines_state(gL, 2) == S_DONE || lines_state(gNB, 2) == S_DONE;   /* the other patch still on */
    return keep || fst == S_ORIG ? 0 : lines_write(f, 1, 0);
}
static void tog_tick(void) {
    for (int i = 0; i < NTOG; i++) {
        const struct vtog *t = &TOG[i];
        if (!row_here(t->title_rva, joaat_l(t->key))) { g_tog_last[i] = -1; continue; }
        if (t->cfg) {                                                          /* start-only patch: the row = vipatch.txt */
            int gi = cfg_index(t->name); if (gi < 0) continue;
            uint8_t v = 0;
            if (g_tog_last[i] < 0) { v = (uint8_t)g_on[gi]; phys_rw(g_base + t->val_rva, &v, 1, 1); g_tog_last[i] = g_on[gi]; continue; }
            if (phys_rw(g_base + t->val_rva, &v, 1, 0) || (v != 0) == g_tog_last[i]) continue;
            g_tog_last[i] = v != 0; g_on[gi] = v != 0;
            int r = cfg_set(t->name, v != 0);
            lg("%s row: %s from the next start%s", t->name, v ? "on" : "off", r ? " (vipatch.txt NOT written)" : "");
            if (!r) notify("%s %s (next start)", t->name, v ? "on" : "off");
            continue;
        }
        int st = lines_state(t->l, t->n), on = st == S_DONE;
        if (t->l == gL && st != S_DONE && lines_state(gL, 2) == S_ORIG) st = S_ORIG;          /* only the shared force line is in */
        if (t->alt && lines_state(t->alt, t->altn) == S_DONE) on = 1;          /* vipatch.txt form of the patch */
        uint8_t v = 0;
        if (g_tog_last[i] < 0) { v = (uint8_t)on; phys_rw(g_base + t->val_rva, &v, 1, 1); g_tog_last[i] = on; continue; }
        if (phys_rw(g_base + t->val_rva, &v, 1, 0)) continue;
        int want = v != 0;
        if (want == g_tog_last[i]) continue;
        g_tog_last[i] = want;
        if (want == on) continue;
        int r;
        if (want && t->l == gNB) r = st == S_ORIG ? (nb_force(1) || lines_write(t->l, t->n, 1)) : -1;   /* force line before the slot call */
        else if (want && t->l == gL) r = st == S_ORIG ? lines_write(gL, 2, 1) | nb_force(1) : -1;
        else if (want) r = st == S_ORIG ? lines_write(t->l, t->n, 1) : -1;
        else if (t->l == gNB && st == S_DONE) r = lines_write(t->l, t->n, 0) | nb_force(0);
        else if (t->l == gL && st == S_DONE) r = lines_write(gL, 2, 0) | nb_force(0);
        else if (st == S_DONE) r = lines_write(t->l, t->n, 0);
        else r = lines_write(t->alt, t->altn, 0);                             /* vipatch.txt form: back to the originals */
        lg("%s row: %s%s", t->name, want ? "on" : "off", r ? " (FAILED: bytes not as expected)" : "");
        if (!r) {
            notify("%s %s", t->name, want ? "on" : "off");
            int gi = cfg_index(t->name);                                         /* keep it for the next start too */
            if (gi >= 0 && g_on[gi] != want) { g_on[gi] = want; if (cfg_set(t->name, want)) lg("  vipatch.txt NOT written"); }
        }
    }
}
/* ---- Ultrawide row (0 off, 1 = 21:9, 2 = 32:9), switched live. The aspect is an immediate in the UW cave (two copies);
   the shared projection hook 0x196C03C is pointed at the UW cave or back at the FOV cave (rel32 only = live safe).
   Only the first switch-on of a session installs the cave (not running yet) and the 8-byte site 0xA7A30C. Off = 16:9 (neutral). */
#define UW_CAVE  0x8F6A220u
#define FOV_HOOK 0x8F6A2C1u
#define UW_SITE  0x196C03Cu
static const uint32_t UW_ASP[3] = { 0x3FE38E39u, 0x40155555u, 0x40638E39u };   /* 16:9, 21:9 (2.333), 32:9 (3.556) */
static int g_uw_last = -1;
static int32_t rel5(uint32_t site, uint32_t to) { return (int32_t)(to - (site + 5)); }
static void uw_tick(void) {
    if (!row_here(OWNTOG_TITLE_5, joaat_l("vip_ultrawide"))) { g_uw_last = -1; return; }
    uint8_t s[8]; int32_t rel = 0; uint32_t imm = 0, v = 0;
    if (phys_rw(g_base + UW_SITE, s, 8, 0) || phys_rw(g_base + UW_CAVE + 0x11, &imm, 4, 0)) return;
    memcpy(&rel, s + 1, 4);
    int to_uw = s[0] == 0xE9 && rel == rel5(UW_SITE, UW_CAVE);
    int cur = to_uw ? (imm == UW_ASP[2] ? 2 : imm == UW_ASP[1] ? 1 : 0) : 0;
    if (g_uw_last < 0) { v = (uint32_t)cur; phys_rw(g_base + OWNTOG_VAL_5, &v, 4, 1); g_uw_last = cur; return; }
    if (phys_rw(g_base + OWNTOG_VAL_5, &v, 4, 0)) return;
    if (v > 2) { v = 2; phys_rw(g_base + OWNTOG_VAL_5, &v, 4, 1); }
    if ((int)v == g_uw_last) return;
    g_uw_last = (int)v;
    if ((int)v == cur) return;
    int r = 0; uint32_t a = UW_ASP[v];
    if (v) {
        if (lines_state(&gW21[0], 1) == S_ORIG) r |= lines_write(&gW21[0], 1, 1);          /* cave (not running yet) */
        r |= phys_rw(g_base + UW_CAVE + 0x11, &a, 4, 1) | phys_rw(g_base + UW_CAVE + 0x3F, &a, 4, 1);
        if (lines_state(&gW21[2], 1) == S_ORIG) r |= lines_write(&gW21[2], 1, 1);          /* aspect site 0xA7A30C, once */
        if (!to_uw) {
            if (s[0] == 0xE9) { int32_t nr = rel5(UW_SITE, UW_CAVE); r |= phys_rw(g_base + UW_SITE + 1, &nr, 4, 1); }
            else r |= lines_write(&gW21[1], 1, 1);
        }
    } else {
        r |= phys_rw(g_base + UW_CAVE + 0x11, &a, 4, 1) | phys_rw(g_base + UW_CAVE + 0x3F, &a, 4, 1);   /* 16:9 = neutral */
        if (lines_state(gV, 2) == S_DONE) { int32_t nr = rel5(UW_SITE, FOV_HOOK); r |= phys_rw(g_base + UW_SITE + 1, &nr, 4, 1); }
        else r |= lines_write(&gW21[1], 1, 0);
    }
    static const char *UWN[3] = { "off", "21:9", "32:9" };
    lg("Ultrawide row: %s%s", UWN[v], r ? " (FAILED)" : "");
    if (!r) {
        notify("Ultrawide %s", UWN[v]);
        int i21 = cfg_index("Ultrawide 21:9"), i32 = cfg_index("Ultrawide 32:9");   /* keep it for the next start too */
        if (i21 >= 0 && g_on[i21] != (v == 1)) { g_on[i21] = v == 1; cfg_set("Ultrawide 21:9", v == 1); }
        if (i32 >= 0 && g_on[i32] != (v == 2)) { g_on[i32] = v == 2; cfg_set("Ultrawide 32:9", v == 2); }
    }
}
/* ---- VI-PATCH > Camera > "First Person FOV" (own uint row 0..74, value u32 in our bss, the game never saves it; FP-FOV-ROW.md).
   0 = Off: S+8 = 100, the FOV cave leaves the first-person view alone, only the game's own First Person > Field of View
   setting counts. 1..74 -> 30 + 5*v percent (14 = 100 %, 35..400 %), the same mapping as the old third-person row.
   The cave multiplies tan(FOV/2) of the FINAL first-person camera FOV, i.e. after the game applied its own slider, so the
   two stack (game slider = base, row = zoom on top) and nobody writes the other's value: they cannot fight.
   The value is kept in /data/vi-patch/fpfovrow.txt (no file = 0 = Off) and put back into the row at first sight. */
#define FPFOV_MAX  74u
#define FPFOV_FILE DIR_ "/fpfovrow.txt"
#define GAME_FPFOV     0x8ECu          /* settings obj+0x8EC: game's MO_FPS_FOV (uint 0..20, default 13), read only, for the log */
#define GAME_FPFOV_VEH 0x8F0u          /* obj+0x8F0: MO_FPS_VEH_FOV (uint 0..20, default 10), read only */
static int g_fpfov_last = -1;
static uint32_t fpfov_saved(void) {
    FILE *m = fopen(FPFOV_FILE, "r"); int s = 0;
    if (m) { if (fscanf(m, "%d", &s) != 1) s = 0; fclose(m); }
    return s < 0 || s > (int)FPFOV_MAX ? 0u : (uint32_t)s;
}
static void fpfov_save(uint32_t s) { FILE *m = fopen(FPFOV_FILE, "w"); if (m) { fprintf(m, "%u\n", s); fclose(m); } }
static void fpfov_log(const char *what, uint32_t v) {
    uint64_t obj = settings_obj(); uint32_t gf = 0xffffffffu, gv = 0xffffffffu;
    if (obj) { phys_rw(obj + GAME_FPFOV, &gf, 4, 0); phys_rw(obj + GAME_FPFOV_VEH, &gv, 4, 0); }
    if (v) lg("First person FOV row: %s %u -> %u%% on top of the game setting (game FP FOV %d, vehicle %d)", what, v, 30 + 5 * v, (int)gf, (int)gv);
    else lg("First person FOV row: %s Off -> game setting only (game FP FOV %d, vehicle %d)", what, (int)gf, (int)gv);
}
static void fpfov_tick(void) {
    if (!g_game || !row_here(OWNTOG_TITLE_9, joaat_l("vip_fp_fov"))) { g_fpfov_last = -1; g_fp_pct = 100; return; }
    uint32_t v = 0;
    if (g_fpfov_last < 0) {                                   /* first sight this launch: the saved value into the row */
        v = fpfov_saved();
        if (phys_rw(g_base + OWNTOG_VAL_9, &v, 4, 1)) return;
        g_fpfov_last = (int)v; g_fp_pct = v ? (int)(30 + 5 * v) : 100;
        fpfov_log("restored", v);
        return;
    }
    if (phys_rw(g_base + OWNTOG_VAL_9, &v, 4, 0)) return;
    if (v > FPFOV_MAX) { v = FPFOV_MAX; phys_rw(g_base + OWNTOG_VAL_9, &v, 4, 1); }
    if ((int)v == g_fpfov_last) return;
    g_fpfov_last = (int)v; g_fp_pct = v ? (int)(30 + 5 * v) : 100;
    fpfov_save(v);
    fpfov_log("set", v);
    if (v) notify("First person FOV %u%%", 30 + 5 * v); else notify("First person FOV off (game setting)");
}
/* ---- VI-PATCH > Gore > "Dismemberment" (own uint row 0..100, 1.9.4, GORE.md / issue #170). 0 = game default (gDM out).
   1..100 = the bullet cut chance is at least v %: dm_tick writes v / 100 into DM_CH (own block, read by the gDM cave) and puts
   gDM in (cave, whole arm / leg filter off, roll site). 100 = every limb / head hit cuts. Payload only (own block): the row
   waits until the block is made. The value is kept in /data/vi-patch/dismrow.txt (no file = 0) and put back at first sight. */
#define DM_CH    0xE803038u
#define DM_FILE  DIR_ "/dismrow.txt"
static int g_dm_last = -1;
static uint32_t dm_saved(void) {
    FILE *m = fopen(DM_FILE, "r"); int s = 0;
    if (m) { if (fscanf(m, "%d", &s) != 1) s = 0; fclose(m); }
    return s < 0 || s > 100 ? 0u : (uint32_t)s;
}
static int dm_apply(uint32_t v) {
    int st = lines_state(gDM, 3);
    float f = (float)v / 100.0f;
    if (v) {
        if (phys_rw(g_base + DM_CH, &f, 4, 1)) return -1;              /* chance first, then the cave / jump */
        return st == S_DONE ? 0 : st == S_ORIG ? lines_write(gDM, 3, 1) : -1;
    }
    int r = st == S_ORIG ? 0 : st == S_DONE ? lines_write(gDM, 3, 0) : -1;
    phys_rw(g_base + DM_CH, &f, 4, 1);
    return r;
}
static void dm_tick(void) {
    if (!g_game || !g_own || !row_here(OWNTOG_TITLE_22, joaat_l("vip_dismember"))) { if (!g_game) g_dm_last = -1; return; }
    uint32_t v = 0;
    if (g_dm_last < 0) {                                       /* first sight this launch: the saved value into the row */
        v = dm_saved();
        if (phys_rw(g_base + OWNTOG_VAL_22, &v, 4, 1)) return;
        g_dm_last = (int)v;
        int r = dm_apply(v);
        lg("Dismemberment row: restored %u%%%s", v, r ? " (FAILED: bytes not as expected)" : "");
        return;
    }
    if (phys_rw(g_base + OWNTOG_VAL_22, &v, 4, 0)) return;
    if (v > 100) { v = 100; phys_rw(g_base + OWNTOG_VAL_22, &v, 4, 1); }
    if ((int)v == g_dm_last) return;
    g_dm_last = (int)v;
    FILE *m = fopen(DM_FILE, "w"); if (m) { fprintf(m, "%u\n", v); fclose(m); }
    int r = dm_apply(v);
    lg("Dismemberment row: %u%%%s", v, r ? " (FAILED: bytes not as expected)" : "");
    if (!r) { if (v) notify("Dismemberment %u%%", v); else notify("Dismemberment off (game default)"); }
}
/* No Motion Blur: gMB only stops the settings loader, which ran at boot, so the two strength floats it wrote
   (3rd person, first person) are zeroed here while the patch is on and given back when it goes off. */
#define MB_STR 0xC62C408u
static float g_mb_save[2]; static int g_mb_saved, g_mb_on = -1;
static void mb_tick(void) {
    float f[2], z[2] = { 0.0f, 0.0f };
    int on = lines_state(gMB, 2) == S_DONE;
    if (phys_rw(g_base + MB_STR, f, 8, 0)) return;
    if (on && (f[0] != 0.0f || f[1] != 0.0f)) {
        if (!g_mb_saved) { memcpy(g_mb_save, f, 8); g_mb_saved = 1; }
        phys_rw(g_base + MB_STR, z, 8, 1);
    } else if (!on && g_mb_on == 1 && f[0] == 0.0f && f[1] == 0.0f) {
        float d[2] = { 0.2f, 0.2f };                         /* visualsettings default when nothing was saved */
        phys_rw(g_base + MB_STR, g_mb_saved ? g_mb_save : d, 8, 1);
        g_mb_saved = 0;
    }
    g_mb_on = on;
}
/* 120 Hz output without PS Patch System: the same method as PS Patch System (illusionyy, Apache-2.0,
   host/shellcode/user_videoout_120hz.cpp): sceVideoOutOpen is hooked, then IsOutputSupported / ConfigureOutput(handle, 15).
   Nothing else changes (like PS Patch System "120 Hz forced"). Freeze-at-launch + GOT slot route: HSgod's research. Late call (the system resets the output during startup,
   a later call sticks): timing idea from Swordpdf/ps5-mvfg (GPL-3.0), no code taken. */
#define HZ_GOT  0xA3EAA00u          /* GOT slot: sceVideoOutOpen */
#define HZ_CAVE 0x8F6BE00u
#define HZ_GOTRB 0xA3EAA28u         /* GOT slot: sceVideoOutRegisterBuffers2 */
#define HZ_GOTSF 0xA3EAAB8u         /* GOT slot: sceVideoOutSetFlipRate (its recalculation resets the output to 60 Hz) */
#define HZ_S    0xE7C7E80u          /* bss: real, isp, cfg (u64), stat, r1, r2, handle (u32) */
static int g_hz_state, g_pad_state, g_hz_arms; static int64_t g_hz_t0; static uint32_t g_hz_nre;
static int hz_wanted(void) { int gi = cfg_index("120 Hz"); return gi >= 0 && g_on[gi]; }
/* called right after the game appeared, with the game stopped (SIGSTOP); resumes it briefly while libs load */
static void hz_install(pid_t pid) {
    uint64_t base = 0; uint32_t h = 0; intptr_t op = 0, isp = 0, cfg = 0, rb = 0, sf = 0; uint64_t slot = 0;
    for (int t = 0; t < 600; t++) {
        if (!base) base = eboot_base(pid);
        if (base && !g_cr3) g_cr3 = proc_cr3(pid);
        if (base && g_cr3 && !kernel_dynlib_handle(pid, "libSceVideoOut.sprx", &h) && h) {
            op = kernel_dynlib_dlsym(pid, h, "sceVideoOutOpen");
            isp = kernel_dynlib_dlsym(pid, h, "sceVideoOutIsOutputSupported");
            cfg = kernel_dynlib_dlsym(pid, h, "sceVideoOutConfigureOutput");
            rb = kernel_dynlib_dlsym(pid, h, "sceVideoOutRegisterBuffers2");
            sf = kernel_dynlib_dlsym(pid, h, "sceVideoOutSetFlipRate");
            if (op && isp && cfg && !phys_rw(base + HZ_GOT, &slot, 8, 0) && slot) break;
        }
        kill(pid, SIGCONT); usleep(5000); kill(pid, SIGSTOP);
    }
    if (!base || !op || !isp || !cfg || !slot) { lg("120 Hz: libSceVideoOut not ready (base %llx open %llx slot %llx)", (unsigned long long)base, (unsigned long long)op, (unsigned long long)slot); return; }
    g_base = base;
    uint64_t cave = base + HZ_CAVE;
    if (slot == cave) { lg("120 Hz: hook already in"); return; }
    if (slot != (uint64_t)op) { lg("120 Hz: Open slot %llx is not libSceVideoOut %llx (other tool?): not touched", (unsigned long long)slot, (unsigned long long)op); return; }
    uint64_t v[3] = { slot, (uint64_t)isp, (uint64_t)cfg }; uint32_t z[4] = { 0, 0, 0, 0 }; uint64_t chk = 0;
    int st = lines_state(gHZ, 1);
    if (st != S_ORIG && st != S_DONE) { lg("120 Hz: cave area not free (state %d)", st); return; }
    if ((st == S_ORIG && lines_write(gHZ, 1, 1)) || phys_rw(base + HZ_S, v, 24, 1) || phys_rw(base + HZ_S + 24, z, 16, 1)) { lg("120 Hz: cave/bss write failed"); return; }
    uint64_t zz[3] = { 0, 0, 0 }; phys_rw(base + HZ_S + 0x28, zz, 24, 1);      /* rb, sf, re-apply counters */
    /* the game resets the output to 60 Hz when it recalculates its flip rate: re-apply 120 Hz after these two calls */
    static const struct { uint32_t got, ent, bss; const char *nm; } RE[2] = { { HZ_GOTRB, 0x90, 0x28, "RegisterBuffers2" }, { HZ_GOTSF, 0xa0, 0x30, "SetFlipRate" } };
    intptr_t fn[2] = { rb, sf };
    for (int i = 0; i < 0; i++) {   /* re-apply hooks OFF: re-configuring after SetFlipRate/RegisterBuffers2 made RegisterBuffers2 fail (crash 0x851E0E2) */
        uint64_t sv = 0, ent = cave + RE[i].ent, real = (uint64_t)fn[i];
        if (!fn[i] || phys_rw(base + RE[i].got, &sv, 8, 0) || sv != real) { lg("120 Hz: %s slot %llx is not libSceVideoOut %llx: not hooked", RE[i].nm, (unsigned long long)sv, (unsigned long long)real); continue; }
        if (phys_rw(base + HZ_S + RE[i].bss, &real, 8, 1) || phys_rw(base + RE[i].got, &ent, 8, 1)) lg("120 Hz: %s hook write failed", RE[i].nm);
        else lg("120 Hz: %s hooked (120 Hz applied again after it)", RE[i].nm);
    }
    if (phys_rw(base + HZ_GOT, &cave, 8, 1) || phys_rw(base + HZ_GOT, &chk, 8, 0) || chk != cave) { lg("120 Hz: GOT write failed"); return; }
    lg("120 Hz: Open hooked before the game opened VideoOut (open %llx isp %llx cfg %llx)", (unsigned long long)op, (unsigned long long)isp, (unsigned long long)cfg);
}
/* ---- ShellCore HFR: port of PS Patch System (illusionyy, Apache-2.0): patch/patch_shellcore.c patchShellcore() +
   patchGetAppInfoSfo(), host/shellcode/shellcore_attribute.cpp enableHFR(), shared/shellcore_attr.h, shared/dynlib.h.
   Without it SceShellUI puts the app back to its default 60 Hz mode right after the game's ConfigureOutput(15):
   ShellCore's app info must say the app allows HFR / VRR. PS Patch System does it for every app; here only PPSA38500.
   Same steps: stop SceShellCore, make its main module RWX, use its .eh_frame as code cave, redirect the GetAppInfo call
   (found with PS Patch System's ps5 patterns) to a hook that calls the original then sets ATTRIBUTE3 kHFR | kVRR.
   Lasts until reboot. Hook source: runs/hz120/hfr.asm. */
typedef struct {                       /* shared/dynlib.h dynlib_obj_t (PS5) */
    unsigned long next, path, unknown0[2]; unsigned int refcount; unsigned long handle;
    unsigned long mapbase, mapsize, textsize, database, datasize, unknown1, unknown1size, entry, unknown2, vaddrbase;
    unsigned int tlsindex; unsigned long tlsinit, tlsinitsize, tlssize, tlsoffset, tlsalign, pltgot, unknown3[6], init, fini;
    unsigned long eh_frame_hdr, eh_frame_hdr_size, eh_frame, eh_frame_size; int status, flags;
    unsigned long unknown4[5], dynsec, unknown5[6];
} sc_obj_t;
static int sc_dynlib_obj(pid_t pid, unsigned long handle, sc_obj_t *o) {   /* shared/dynlib.c: proc + 0x3e8 = object list */
    intptr_t kproc = kernel_get_proc(pid); unsigned long k = 0;
    if (!kproc || kernel_copyout(kproc + 0x3e8, &k, 8) < 0) return -1;
    for (int n = 0; k && n < 512; n++) {
        if (kernel_copyout((intptr_t)k, o, sizeof *o) < 0) return -1;
        if (o->handle == handle) return 0;
        k = o->next;
    }
    return -1;
}
static int sc_match(const uint8_t *m, const char *pat) {      /* "e8 ? ? ..." , ? = any byte */
    for (const char *p = pat; *p; ) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (*p == '?') { p++; m++; continue; }
        unsigned v; if (sscanf(p, "%2x", &v) != 1 || *m != (uint8_t)v) return 0;
        p += 2; m++;
    }
    return 1;
}
static uintptr_t sc_scan(pid_t pid, uintptr_t start, size_t size, const char *pat, size_t off) {   /* memory.c pid_chunk_scan */
    static uint8_t mem[8192];
    size_t plen = 0;
    for (const char *p = pat; *p; p++) if (*p != ' ' && (p == pat || p[-1] == ' ')) plen++;
    for (size_t i = 0; i + sizeof mem <= size; i += sizeof mem) {
        if (kernel_proc_copyout(pid, (intptr_t)(start + i), mem, sizeof mem)) continue;
        for (size_t j = 0; j + plen <= sizeof mem; j++) if (sc_match(mem + j, pat)) return start + i + j + off;
    }
    return 0;
}
static const uint8_t HFR4[] = { 0x53, 0x41, 0x54, 0x41, 0x55, 0x48, 0x89, 0xfb, 0x49, 0x89, 0xcc, 0x48, 0xb8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xff, 0xd0, 0x41, 0x89, 0xc5, 0x48, 0x85, 0xdb, 0x74, 0x27, 0x4d, 0x85, 0xe4, 0x74, 0x22, 0x48, 0xb8, 0x50, 0x50, 0x53, 0x41, 0x33, 0x38, 0x35, 0x30, 0x48, 0x39, 0x03, 0x75, 0x13, 0x66, 0x83, 0x7b, 0x08, 0x30, 0x75, 0x0c, 0x41, 0x81, 0x8c, 0x24, 0xef, 0xbe, 0xad, 0x7e, 0x40, 0x00, 0x04, 0x00, 0x44, 0x89, 0xe8, 0x41, 0x5d, 0x41, 0x5c, 0x5b, 0xc3 };   /* GetAppInfo(title, p2, p3, pInfo): fw 9.00+ */
static const uint8_t HFR3[] = { 0x53, 0x41, 0x54, 0x41, 0x55, 0x48, 0x89, 0xfb, 0x49, 0x89, 0xd4, 0x48, 0xb8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xff, 0xd0, 0x41, 0x89, 0xc5, 0x48, 0x85, 0xdb, 0x74, 0x27, 0x4d, 0x85, 0xe4, 0x74, 0x22, 0x48, 0xb8, 0x50, 0x50, 0x53, 0x41, 0x33, 0x38, 0x35, 0x30, 0x48, 0x39, 0x03, 0x75, 0x13, 0x66, 0x83, 0x7b, 0x08, 0x30, 0x75, 0x0c, 0x41, 0x81, 0x8c, 0x24, 0xef, 0xbe, 0xad, 0x7e, 0x40, 0x00, 0x04, 0x00, 0x44, 0x89, 0xe8, 0x41, 0x5d, 0x41, 0x5c, 0x5b, 0xc3 };   /* GetAppInfo(title, p2, pInfo) */
static void hfr_shellcore(void) {
    static const struct { const char *pat; size_t off; } PAT[] = {    /* patch_shellcore.c ps5_patterns */
        { "e8 ? ? ? ? 48 8b 85 ? ? ? ? 4c 89 ? ? 89 ? 48 8b 70 10 e8 ? ? ? ?", 22 },             /* 4.00-6.00 & 8.00 */
        { "49 8b 76 10 4c 89 ef 4c 89 e2 e8 ? ? ? ? 85 c0 0f 89", 10 },                          /* 7.00 */
        { "48 8b 85 ? ? ? ? 48 8d 75 ? 4c 89 ef 4c 89 ? 48 8b 50 10 e8 ? ? ? ? 41 89 ?", 21 },   /* 9.00+ - 10.00+ */
        { "49 8b 55 10 48 8b bd ? ? ? ? 48 8d 75 ? 4c 89 e1 e8 ? ? ? ? 41 89 c6", 18 },          /* 11.00+ */
        { "49 8b 55 10 48 8b bd ? ? ? ? 48 8b 8d ? ? ? ? 48 8d 75 ? e8 ? ? ? ? 41 89 c6", 22 },  /* 12.00+ */
    };
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 }; size_t sz = 0; uint8_t *buf, *p; pid_t sc = -1;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !(buf = malloc(sz))) return;
    if (!sysctl(mib, 4, buf, &sz, NULL, 0))
        for (p = buf; p < buf + sz;) {
            struct kinfo_proc *ki = (struct kinfo_proc *)p;
            if (ki->ki_structsize <= 0) break;
            p += ki->ki_structsize;
            if (!strcmp(ki->ki_comm, "SceShellCore")) { sc = ki->ki_pid; break; }
        }
    free(buf);
    if (sc < 0) { lg("HFR: SceShellCore not found"); return; }
    sc_obj_t o; memset(&o, 0, sizeof o);
    if (sc_dynlib_obj(sc, 0, &o) || !o.mapbase || !o.mapsize || !o.eh_frame || o.eh_frame_size < 0x100) { lg("HFR: ShellCore module info not read"); return; }
    uint32_t fw = kernel_get_fw_version() >> 16;                     /* shellcore_attribute.cpp get_ps5_attr() */
    uint32_t attr = (fw >= 0x100 && fw <= 0x1060) ? 0x26c : (fw >= 0x1100 && fw <= 0x1300) ? 0x1f4 : 0x214;
    if (kill(sc, SIGSTOP)) { lg("HFR: could not stop SceShellCore"); return; }
    int prot = kernel_mprotect(sc, (intptr_t)o.mapbase, o.mapsize, 7);   /* PROT_READ | PROT_WRITE | PROT_EXEC, like patchShellcore() */
    uintptr_t site = 0; int idx = -1;
    for (int i = 0; i < (int)(sizeof PAT / sizeof PAT[0]) && !site; i++) if ((site = sc_scan(sc, o.mapbase, o.mapsize, PAT[i].pat, PAT[i].off))) idx = i;
    uint8_t c[5] = { 0 }; int32_t rel = 0;
    if (!site || kernel_proc_copyout(sc, (intptr_t)site, c, 5) || c[0] != 0xe8) {
        lg("HFR: GetAppInfo call not found (mprotect %d, site %llx) - nothing written", prot, (unsigned long long)site);
        kill(sc, SIGCONT); return;
    }
    memcpy(&rel, c + 1, 4);
    uintptr_t orig = site + 5 + (intptr_t)rel, ehe = o.eh_frame + o.eh_frame_size;
    if (orig >= o.eh_frame && orig < ehe) { lg("HFR: GetAppInfo call already hooked (PS Patch System or earlier run): left alone"); kill(sc, SIGCONT); return; }
    if (orig < o.mapbase || orig >= o.mapbase + o.mapsize) { lg("HFR: GetAppInfo call goes outside ShellCore (%llx): other tool, left alone", (unsigned long long)orig); kill(sc, SIGCONT); return; }
    int is_new = idx > 1;                                            /* patchGetAppInfoSfo: is_new_fw_ps5 = idx > 1 -> Hook2 (pInfo = arg 4) */
    uint8_t cave[sizeof HFR4]; memcpy(cave, is_new ? HFR4 : HFR3, sizeof cave);
    uint64_t o64 = orig; uint32_t a3 = attr + 8;                     /* struct attr: ATTRIBUTE3 is the third u32 */
    memcpy(cave + 13, &o64, 8); memcpy(cave + 62, &a3, 4);
    uintptr_t at = (ehe - 0x80) & ~(uintptr_t)0xf;                   /* end of .eh_frame (PS Patch System's own frame starts at the beginning) */
    int64_t d = (int64_t)at - (int64_t)(site + 5);
    uint8_t chk[sizeof cave];
    if (at < o.eh_frame || d > 0x7fffffff || d < -0x80000000LL || kernel_proc_copyin(sc, cave, (intptr_t)at, sizeof cave) ||
        kernel_proc_copyout(sc, (intptr_t)at, chk, sizeof chk) || memcmp(chk, cave, sizeof cave)) {
        lg("HFR: cave write failed at %llx", (unsigned long long)at); kill(sc, SIGCONT); return;
    }
    int32_t nrel = (int32_t)d, back = 0;
    if (kernel_proc_copyin(sc, &nrel, (intptr_t)(site + 1), 4) || kernel_proc_copyout(sc, (intptr_t)(site + 1), &back, 4) || back != nrel) {
        lg("HFR: call write failed at %llx", (unsigned long long)site); kill(sc, SIGCONT); return;
    }
    kill(sc, SIGCONT);
    lg("HFR: ShellCore GetAppInfo hooked (pattern %d, site %llx, orig %llx, cave %llx, attr 0x%x, fw %x, mprotect %d)",
       idx, (unsigned long long)site, (unsigned long long)orig, (unsigned long long)at, attr, fw, prot);
}
/* 120 Hz + 60 FPS pacing (issue #111: flicker on a PS5 Pro): with frame lock auto the game shows each frame for
   60 / fps refreshes (0x44A326D, clamp 1..4; two more copies). Our 60 FPS sets fps = 60, so at 120 Hz that is 1 refresh
   and frames are shown for uneven times. Like HSgod's payload (ps5-fpsunlocker-gta6, built-in 120 Hz) the 60 / 61
   constants become 120 / 121 while 120 Hz is on: 120 / 60 = 2 refreshes = even 60 FPS. Only with 60 FPS (40 FPS uses its
   own fixed lock); never when 120 Hz did not come on (60 FPS would become 30). */
static const struct pline gHZK[] = {
    { 0x44A326E, 1, "3c", "78" }, { 0x44A3288, 1, "3d", "79" },
    { 0x851C81E, 1, "3c", "78" }, { 0x851C838, 1, "3d", "79" },
    { 0x852228C, 1, "3c", "78" }, { 0x85222A7, 1, "3d", "79" },
};
#define FRAMELOCK 0xE7BBB08u        /* u8 requested frame lock, 0xFF = auto: writing it makes the game redo SetFlipRate */
static void hz_pacing(void) {
    int g60 = cfg_index("60 FPS"), g40 = cfg_index("40 FPS");
    if (g60 < 0 || !g_on[g60] || (g40 >= 0 && g_on[g40])) { lg("120 Hz pacing: left stock (60 FPS not the active cap)"); return; }
    int st = lines_state(gHZK, 6);
    if (st != S_DONE) {
        if (st != S_ORIG) { lg("120 Hz pacing: SKIPPED (bytes not 01.002.001 originals)"); return; }
        if (lines_write(gHZK, 6, 1)) { lg("120 Hz pacing: write FAILED"); return; }
    }
    /* the byte holds the interval the game already picked (1 with the old constants): set it back to auto (0xFF, like
       HSgod's SetFlipRate recalculation) so the game picks again with 120 -> 2 (console 2026-12-01: 0x01 -> 0x02) */
    uint8_t lock = 0, ff = 0xFF;
    phys_rw(g_base + FRAMELOCK, &lock, 1, 0);
    phys_rw(g_base + FRAMELOCK, &ff, 1, 1);
    lg("120 Hz pacing: each 60 FPS frame on 2 refreshes (frame lock was 0x%02x, set to auto)", lock);
}
static void hz_tick(void) {
    if (!hz_wanted() || g_hz_state > 2) return;
    if (g_hz_state == 2) {
        /* v5: the cave asks for 120 Hz on every sceVideoOutOpen (like HSgod's wrapper), so there is no late call any more
           (one switch). For the log: how often the game opened the screen, and the result after the last open. */
        uint32_t r[4] = { 0, 0, 0, 0 }, nopen = 0;                  /* stat, r1, r2, handle */
        if (phys_rw(g_base + HZ_S + 24, r, 16, 0) || phys_rw(g_base + HZ_S + 0x34, &nopen, 4, 0)) return;
        if (nopen != g_hz_nre) {
            g_hz_nre = nopen;
            lg("120 Hz: screen opened %u time(s); last handle 0x%x IsOutputSupported = 0x%x ConfigureOutput = 0x%x", nopen, r[3], r[1], r[2]);
        }
        return;
    }
    uint64_t slot = 0;
    if (g_hz_state == 0) {
        if (phys_rw(g_base + HZ_GOT, &slot, 8, 0) || slot != g_base + HZ_CAVE) { lg("120 Hz: not hooked this launch (send the payload before starting the game)"); g_hz_state = 3; return; }
        g_hz_state = 1; g_hz_t0 = now_ms(); return;
    }
    uint32_t r[4] = { 0, 0, 0, 0 };                                 /* stat, r1, r2, handle */
    if (phys_rw(g_base + HZ_S + 24, r, 16, 0)) return;
    if (!r[0]) { if (now_ms() - g_hz_t0 > 60000) { lg("120 Hz: Open never ran"); g_hz_state = 3; } return; }
    lg("120 Hz: handle 0x%x IsOutputSupported = 0x%x ConfigureOutput = 0x%x", r[3], r[1], r[2]);
    g_hz_state = 2;
    if (r[0] != 1) { lg("120 Hz: not supported by this display, staying at 60 Hz"); g_hz_state = 3; return; }
    /* 40 FPS keeps its lock of 3 vblanks = 40 at 120 Hz (as with PS Patch System 120 Hz forced); 60 FPS gets
       hz_pacing() once 120 Hz is really on (after the first late call). */
    lg("120 Hz: on (one switch)");
    notify("120 Hz on");
    hz_pacing();
}
/* Freecam (asm/freecam.asm, R3 + D-pad Left): the cave keeps its state at FC_S (bss tail). Once per game start the
   payload gives it the speed / look values of freecam.txt; when D-pad Up / Down change the speed in game it is saved
   back. On / off is shown as a notification, and the hook counters go to the log (H_CAM has to count every frame). */
#define FC_S     0xE7C7E00u
#define FCCFG    DIR_ "/freecam.txt"
struct fcst { uint32_t on, prev, npad, ncam, ncamon, supp; float yaw, pitch, pos[4], right[4], fwd[4], up[4], speed, look; uint32_t ntog; };
static int g_fc_init; static uint32_t g_fc_tog; static float g_fc_speed, g_fc_look;
static void fc_save(float speed, float look) {
    FILE *f = fopen(FCCFG, "w");
    if (!f) return;
    fprintf(f, "# VI-Patch Freecam (R3 + D-pad Left). Left stick move, right stick look, R1 / L1 up / down,\n"
               "# R2 faster (x5), L2 slower (x0.1), D-pad Up / Down speed x2 / /2 (saved here).\n"
               "# speed = metres per second (0.25 to 128), look = turn speed in radians per second.\n"
               "speed=%.2f\nlook=%.2f\n", (double)speed, (double)look);
    fclose(f);
}
static void fc_read(float *speed, float *look) {
    *speed = 5.0f; *look = 2.0f;
    FILE *f = fopen(FCCFG, "r");
    if (!f) { fc_save(*speed, *look); return; }
    char b[128];
    while (fgets(b, sizeof b, f)) {
        char *k = b; while (*k == ' ' || *k == '\t') k++;
        if (*k == '#' || !strchr(k, '=')) continue;
        float v = (float)atof(strchr(k, '=') + 1);
        if (keyis(k, "speed") && v > 0) *speed = v < 0.25f ? 0.25f : v > 128.0f ? 128.0f : v;
        if (keyis(k, "look") && v > 0) *look = v > 20.0f ? 20.0f : v;
    }
    fclose(f);
}
static void fc_tick(void) {
    const struct pgroup *g = NULL;
    for (int i = 0; i < (int)(sizeof GROUPS / sizeof GROUPS[0]); i++) if (GROUPS[i].l == gFC) g = &GROUPS[i];
    if (!g || group_state(g_base, g) != S_DONE) return;
    struct fcst s;
    if (phys_rw(g_base + FC_S, &s, sizeof s, 0)) return;
    if (!g_fc_init) {
        fc_read(&g_fc_speed, &g_fc_look);
        phys_rw(g_base + FC_S + offsetof(struct fcst, speed), &g_fc_speed, 4, 1);
        phys_rw(g_base + FC_S + offsetof(struct fcst, look), &g_fc_look, 4, 1);
        g_fc_init = 1; g_fc_tog = s.ntog;
        lg("Freecam: speed %.2f m/s, look %.2f rad/s", (double)g_fc_speed, (double)g_fc_look);
        return;
    }
    static int every; static uint32_t last_pad = 0xffffffffu, last_cam;
    if (++every >= 10 && (s.npad != last_pad || s.ncam != last_cam)) {   /* both hooks must count every frame */
        lg("Freecam hooks: pad %u (+%u), camera %u (+%u) in ~10 s, held %08x, %s", s.npad, s.npad - last_pad,
           s.ncam, s.ncam - last_cam, s.prev, s.on ? "on" : "off");
        every = 0; last_pad = s.npad; last_cam = s.ncam;
    }
    if (s.ntog != g_fc_tog) {
        g_fc_tog = s.ntog;
        if (s.on) notify("Freecam on\nL stick move, R stick look\nR1 / L1 up / down, R2 fast, L2 slow\n"
                         "D-pad Up / Down speed x2 / /2 (%.2g m/s)\nR3 + Left: back", (double)s.speed);
        else notify("Freecam off");
        lg("Freecam %s: hooks pad %u, camera %u (%u while on)", s.on ? "on" : "off", s.npad, s.ncam, s.ncamon);
    }
    if (s.speed > 0 && s.speed != g_fc_speed) {
        g_fc_speed = s.speed; fc_save(g_fc_speed, g_fc_look);
        lg("Freecam: speed %.2f m/s (saved)", (double)g_fc_speed);
    }
}
#define GY_S     0xE800900u     /* own memory block (OWN_RVA) */
#define GYCFG    DIR_ "/gyro.txt"
#define GYROWS   DIR_ "/gyrorows.txt"
#define GY_RO    0xE800800u     /* gyro constants (own memory block) */
/* Gyro aim v7 (GYRO-AIM.md): the cave turns the active game camera directly (method: Gyro4All by gfgerard, MIT).
   Settings in the cave's state S (runs/gyroaim/gyro.c struct S): +0x20 mode, sens_yaw, sens_pitch, dz, smooth,
   +0x4C local (0 = player space), +0xC0 tpoff, fpoff. Written every second (the game clears this bss once after start).
   VI-PATCH > Camera rows: Gyro Aim (on/off = the "Gyro aim" group, tog_tick), Third Person, First Person,
   Sensitivity X (yaw, row 14) and Sensitivity Y (pitch, row 18), 1-30, 10 = 1.0 (saved in gyrorows.txt; PR #151 by
   FranLMSP, rows placed for 2.0). gyro.txt = invert_x / invert_y and the advanced values. */
struct gyset { uint32_t mode; float sens_yaw, sens_pitch, dz, smooth; };
static int g_gy_init;
static float g_gy_sens = 1.0f, g_gy_pitch = 1.0f, g_gy_dz = 0.01f, g_gy_sm = 0.0f;
static int g_gy_mode = 1, g_gy_ix, g_gy_iy;
static uint32_t g_gyr[6] = { 1, 1, 10, 10, 0, 0 }; /* rows: third / first person, sensitivity X, Y (PR #151), invert X, Y */
static int g_gyr_last = -1;
static void gy_write_default(void) {
    FILE *f = fopen(GYCFG, "w"); if (!f) return;
    fprintf(f, "# VI-Patch Gyro aim: VI-PATCH tab > Camera > Gyro Aim (hold L2 on foot and turn the controller to aim).\n"
               "# The Camera rows (third / first person, sensitivity X / Y, invert X / Y) are used when they are there; these are the rest.\n"
               "# sensitivity = camera degrees per controller degree (only without the Sensitivity X / Y rows), 0.1 to 10.\n"
               "# pitch = extra factor for up/down on top of the Y row (1 = same as left/right).\n"
               "# invert_x = 1: left/right the other way. invert_y = 1: up/down the other way (only until the Invert rows are switched).\n"
               "# deadzone = rad/s ignored (stops drift, 0.01). smoothing = rad/s below which small shakes are averaged (0 = off, try 0.05).\n"
               "# mode = 1 while L2 is held, 2 always on foot.\n"
               "sensitivity=1.0\npitch=1.0\ninvert_x=0\ninvert_y=0\ndeadzone=0.01\nsmoothing=0\nmode=1\n");
    fclose(f);
}
static void gy_read(void) {
    float sens = 1.0f, sp = 1.0f, dz = 0.01f, sm = 0.0f; int inv_x = 0, inv_y = 0, mode = 1, v3 = 0;
    FILE *f = fopen(GYCFG, "r");
    if (!f) gy_write_default();
    else {
        char b[160];
        while (fgets(b, sizeof b, f)) {
            if (strstr(b, "roll=") || strstr(b, "accel=")) v3 = 1;   /* stick-route test build file */
            char *k = b; while (*k == ' ' || *k == '\t') k++;
            if (*k == '#' || !strchr(k, '=')) continue;
            float v = (float)atof(strchr(k, '=') + 1);
            if (keyis(k, "sensitivity") && v > 0) sens = v < 0.1f ? 0.1f : v > 10.0f ? 10.0f : v;
            if (keyis(k, "pitch") && v > 0) sp = v > 10.0f ? 10.0f : v;
            if (keyis(k, "invert_x")) inv_x = v != 0;
            if (keyis(k, "invert_y")) inv_y = v != 0;
            if (keyis(k, "deadzone") && v >= 0) dz = v > 0.5f ? 0.5f : v;
            if (keyis(k, "smoothing") && v >= 0) sm = v > 1.0f ? 1.0f : v;
            if (keyis(k, "mode") && (v == 1 || v == 2)) mode = (int)v;
        }
        fclose(f);
        if (v3) { lg("Gyro aim: gyro.txt from a test build, written again with the defaults"); gy_write_default();
                  sens = 1.0f; sp = 1.0f; inv_x = inv_y = 0; dz = 0.01f; sm = 0.0f; mode = 1; }
    }
    g_gy_sens = sens; g_gy_pitch = sp; g_gy_dz = dz; g_gy_sm = sm; g_gy_mode = mode; g_gy_ix = inv_x; g_gy_iy = inv_y;
}
/* gyrorows.txt: tp fp sensX sensY invX invY. Older files: 3 values (one sensitivity for both axes) or 4 (no invert):
   the invert rows then start from gyro.txt invert_x / invert_y. */
static void gyrows_load(void) {
    FILE *f = fopen(GYROWS, "r"); unsigned a[6];
    if (!g_gy_init) { gy_read(); g_gy_init = 1; }
    g_gyr[4] = g_gy_ix != 0; g_gyr[5] = g_gy_iy != 0;
    if (f) {
        int n = fscanf(f, "%u %u %u %u %u %u", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]);
        if (n == 3 && a[2] >= 1 && a[2] <= 30) a[3] = a[2];
        if (n < 6) { a[4] = g_gyr[4]; a[5] = g_gyr[5]; }
        if (n >= 3 && a[2] >= 1 && a[2] <= 30 && a[3] >= 1 && a[3] <= 30)
            for (int i = 0; i < 6; i++) g_gyr[i] = (i == 2 || i == 3) ? a[i] : a[i] != 0;
        fclose(f);
    }
}
static void gyrows_save(void) {
    FILE *f = fopen(GYROWS, "w");
    if (f) { fprintf(f, "%u %u %u %u %u %u\n", g_gyr[0], g_gyr[1], g_gyr[2], g_gyr[3], g_gyr[4], g_gyr[5]); fclose(f); }
}
#define GYR_N 6
#define GYR_SLIDER(i) ((i) == 2 || (i) == 3)
static const uint32_t GYR_TITLE[GYR_N] = { OWNTOG_TITLE_12, OWNTOG_TITLE_13, OWNTOG_TITLE_14, OWNTOG_TITLE_18, OWNTOG_TITLE_19, OWNTOG_TITLE_20 };
static const uint32_t GYR_VAL[GYR_N] = { OWNTOG_VAL_12, OWNTOG_VAL_13, OWNTOG_VAL_14, OWNTOG_VAL_18, OWNTOG_VAL_19, OWNTOG_VAL_20 };
static const char *const GYR_KEY[GYR_N] = { "vip_gyro_tp", "vip_gyro_fp", "vip_gyro_sens", "vip_gyro_sens_y", "vip_gyro_inv_x", "vip_gyro_inv_y" };
static const char *const GYR_NAME[GYR_N] = { "Gyro third person", "Gyro first person", "Gyro sensitivity X", "Gyro sensitivity Y",
                                             "Gyro invert X", "Gyro invert Y" };
/* the 6 setting rows: first sight this launch = saved values into the rows, then follow them. 1 = rows in use */
static int gyrows_tick(void) {
    for (int i = 0; i < GYR_N; i++) if (!row_here(GYR_TITLE[i], joaat_l(GYR_KEY[i]))) { g_gyr_last = -1; return 0; }
    if (g_gyr_last < 0) {
        gyrows_load();
        for (int i = 0; i < GYR_N; i++) {
            if (GYR_SLIDER(i)) phys_rw(g_base + GYR_VAL[i], &g_gyr[i], 4, 1);
            else { uint8_t b = (uint8_t)g_gyr[i]; phys_rw(g_base + GYR_VAL[i], &b, 1, 1); }
        }
        g_gyr_last = 1;
        lg("Gyro aim rows: restored third person %u, first person %u, sensitivity X %u, Y %u, invert X %u, Y %u",
           g_gyr[0], g_gyr[1], g_gyr[2], g_gyr[3], g_gyr[4], g_gyr[5]);
        return 1;
    }
    int changed = -1;
    for (int i = 0; i < GYR_N; i++) {
        uint32_t v = 0;
        if (GYR_SLIDER(i)) {
            if (phys_rw(g_base + GYR_VAL[i], &v, 4, 0)) return 1;
            if (v == 0) { g_gyr_last = -1; return 1; }   /* the menu never gives 0: an empty row (new game) = restore, never save */
            if (v > 30) { v = 30; phys_rw(g_base + GYR_VAL[i], &v, 4, 1); }
        } else { uint8_t b = 0; if (phys_rw(g_base + GYR_VAL[i], &b, 1, 0)) return 1; v = b != 0; }
        if (v != g_gyr[i]) { g_gyr[i] = v; changed = i; }
    }
    if (changed >= 0) {
        gyrows_save();
        if (GYR_SLIDER(changed)) notify("Gyro sensitivity %c %u.%u", changed == 2 ? 'X' : 'Y', g_gyr[changed] / 10, g_gyr[changed] % 10);
        else notify("%s %s", GYR_NAME[changed], g_gyr[changed] ? "on" : "off");
        lg("Gyro aim rows: %s -> %u", GYR_NAME[changed], g_gyr[changed]);
    }
    return 1;
}
static void gy_tick(void) {
    int rows = gyrows_tick();
    const struct pgroup *g = NULL;
    for (int i = 0; i < (int)(sizeof GROUPS / sizeof GROUPS[0]); i++) if (GROUPS[i].l == gGY) g = &GROUPS[i];
    if (!g) return;
    for (int i = 0; i < g->n; i++) {          /* code + site in place? (the bss constants are checked below) */
        struct pgroup one = { g->name, 0, 1, &g->l[i] };
        if (g->l[i].rva != GY_RO && group_state(g_base, &one) != S_DONE) return;
    }
    for (int i = 0; i < g->n; i++) {          /* the game clears this bss after start: put the constants back */
        struct pgroup one = { g->name, 0, 1, &g->l[i] };
        if (g->l[i].rva == GY_RO && group_state(g_base, &one) != S_DONE && !apply_group(g_base, &one))
            lg("Gyro aim: constants written again (the game had cleared them)");
    }
    if (!g_gy_init) { gy_read(); g_gy_init = 1; }
    float syaw = rows ? (float)g_gyr[2] * 0.1f : g_gy_sens;      /* X row (yaw) */
    float spitch = (rows ? (float)g_gyr[3] * 0.1f : g_gy_sens) * g_gy_pitch;   /* Y row (pitch) x gyro.txt pitch */
    int ix = rows ? (int)g_gyr[4] : g_gy_ix, iy = rows ? (int)g_gyr[5] : g_gy_iy;   /* invert: the rows (start from gyro.txt) */
    struct gyset w = { (uint32_t)g_gy_mode, ix ? -syaw : syaw, iy ? -spitch : spitch, g_gy_dz, g_gy_sm };
    uint32_t local = 0, off[2] = { rows ? !g_gyr[0] : 0u, rows ? !g_gyr[1] : 0u };
    struct gyset cur; uint32_t coff[2];
    if (phys_rw(g_base + GY_S + 0x20, &cur, sizeof cur, 0) || phys_rw(g_base + GY_S + 0xC0, coff, 8, 0)) return;
    if (memcmp(&cur, &w, sizeof w) || memcmp(coff, off, 8)) {   /* first time, a row change, or the game cleared it */
        phys_rw(g_base + GY_S + 0x20, &w, sizeof w, 1);
        phys_rw(g_base + GY_S + 0x4C, &local, 4, 1);
        phys_rw(g_base + GY_S + 0xC0, off, 8, 1);
        lg("Gyro aim: mode %u, sensitivity %.2f / %.2f, deadzone %.3f, smoothing %.3f, third person %s, first person %s",
           w.mode, (double)w.sens_yaw, (double)w.sens_pitch, (double)w.dz, (double)w.smooth,
           off[0] ? "off" : "on", off[1] ? "off" : "on");
    }
    static int every; static uint32_t last_f = 0xffffffffu, last_a; uint32_t fa[2];
    if (++every >= 30 && !phys_rw(g_base + GY_S + 0x34, fa, 8, 0)) {
        if (fa[0] != last_f) lg("Gyro aim: pad frames %u (+%u), aiming frames %u (+%u)", fa[0], fa[0] - last_f, fa[1], fa[1] - last_a);
        every = 0; last_f = fa[0]; last_a = fa[1];
    }
}
/* ---- Radio (RADIO-SYSTEM.md sections 6-8, design v2: no skip cave, no silent mode).
   vi-radio.elf (player) and radiocustom.elf (Custom station "add") are built in byte-identical and started as their own
   processes through the loader on 127.0.0.1:9021. Patch group "Custom radio" = the retune gate bypass (gate.asm): the
   clone is tuned without a physical slot, so the game plays it silent. Driver (main thread only):
   once the radio list is stable -> radiocustom "add"; when custom.log shows the station added:
   D1 clone +0x624 = -1 (add copies the template's slot), D5 UI table entry for 0xF60CF1EA (name + icon = the template's),
   then D3 every 250 ms: in a vehicle, its radio on and tuned to Custom -> player resume, else pause. */
#include "vi_radio_elf.h"
#include "radiocustom_elf.h"
#define RADIO_DIR DIR_ "/radio"
#define RC_LOG    RADIO_DIR "/custom.log"
#define RC_CLONE  0xE7C6000u
#define RC_HASH   0xF60CF1EAu        /* joaat("vip_radio_custom"); names table answers it with "Custom" */
static int is_audio(const char *n) {
    const char *d = strrchr(n, '.');
    return d && (!strcasecmp(d, ".mp3") || !strcasecmp(d, ".flac") || !strcasecmp(d, ".wav") || !strcasecmp(d, ".ogg"));
}
static int dir_has_music(const char *p) {
    DIR *d = opendir(p); struct dirent *e; int r = 0;
    while (d && !r && (e = readdir(d))) if (e->d_name[0] != '.' && is_audio(e->d_name)) r = 1;
    if (d) closedir(d);
    return r;
}
static int music_present(void) {
    if (dir_has_music(RADIO_DIR)) return 1;
    for (int u = 0; u < 8; u++) { char p[32]; snprintf(p, sizeof p, "/mnt/usb%d/radio", u); if (dir_has_music(p)) return 1; }
    return 0;
}
static uint32_t fnv32(const unsigned char *b, unsigned n) { uint32_t h = 2166136261u; for (unsigned i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; } return h; }
static int to_loader(const unsigned char *b, unsigned n, const char *what) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(9021); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof a)) { lg("Radio: loader 127.0.0.1:9021 not reachable, %s not started", what); if (s >= 0) close(s); return -1; }
    size_t off = 0;
    while (off < n) { ssize_t k = write(s, b + off, n - off); if (k <= 0) break; off += (size_t)k; }
    close(s);
    lg("Radio: %s sent to the loader (%u of %u bytes, fnv1a32 %08x = the unmodified file, see build output)", what, (unsigned)off, n, fnv32(b, n));
    return off == n ? 0 : -1;
}
static int player_running(void) {           /* the player holds UDP 127.0.0.1:9118 */
    int s = socket(AF_INET, SOCK_DGRAM, 0); if (s < 0) return 0;
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(9118); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int busy = bind(s, (struct sockaddr *)&a, sizeof a) != 0;
    close(s); return busy;
}
/* Radio Volume row (VI-PATCH > Experimental, row 10): 0..10 = 0..100 % of the player's own stream (vi-radio.elf "vol N",
   pkt 5 to its audio service). Not the game or the PS5 system volume. Default 6 (60 %, the player's own default is 70).
   Saved in radiovol.txt; written into radio.txt before the player starts, so it starts at that level with no notification. */
#define RADVOL_FILE DIR_ "/radiovol.txt"
#define RADVOL_DEF  10u
static int g_rv_last = -1;
static uint32_t radvol_saved(void) {
    FILE *m = fopen(RADVOL_FILE, "r"); int s = (int)RADVOL_DEF;
    if (m) { if (fscanf(m, "%d", &s) != 1) s = (int)RADVOL_DEF; fclose(m); }
    return s < 1 || s > 10 ? RADVOL_DEF : (uint32_t)s;     /* 0 is never restored (user 2026-12-03: it went silent by itself) */
}
static void radvol_save(uint32_t v) { FILE *m = fopen(RADVOL_FILE, "w"); if (m) { fprintf(m, "%u\n", v); fclose(m); } }
static void radio_txt_volume(int pct) {      /* volume= line of the player's radio.txt (other lines kept as they are) */
    char buf[2048], out[2200]; size_t n = 0, o = 0; int done = 0;
    FILE *f = fopen(RADIO_DIR "/radio.txt", "r");
    int had = f != NULL;
    if (f) { n = fread(buf, 1, sizeof buf - 1, f); fclose(f); }
    buf[n] = 0;
    if (!had) {                              /* same text the player writes when the file is missing, our volume */
        o = (size_t)snprintf(out, sizeof out, "# VI-Patch radio. Put music (mp3 / flac / wav / ogg) in /data/vi-patch/radio/ or USB:/radio/\n"
            "# mode=car: only in vehicles (pauses on foot), mode=always: everywhere\nmode=car\nshuffle=1\nvolume=%d\n"
            "# autostart=1: play right away; 0: wait for Radio -> On in the VI-PATCH tab\nautostart=0\n", pct);
    } else {
        for (char *l = buf; *l && o < sizeof out - 64;) {
            char *e = strchr(l, '\n'); size_t len = e ? (size_t)(e - l) + 1 : strlen(l);
            if (!strncmp(l, "volume=", 7)) { o += (size_t)snprintf(out + o, sizeof out - o, "volume=%d\n", pct); done = 1; }
            else { memcpy(out + o, l, len); o += len; }
            l += len;
        }
        if (!done) o += (size_t)snprintf(out + o, sizeof out - o, "%svolume=%d\n", (o && out[o - 1] != '\n') ? "\n" : "", pct);
    }
    if ((f = fopen(RADIO_DIR "/radio.txt", "w"))) { fwrite(out, 1, o, f); fclose(f); }
}
/* Custom radio is off by default (user 2026-12-01): "Custom radio=1" in vipatch.txt turns on the patches, the Custom
   station and the player together */
static int radio_wanted(void) { int i = cfg_index("Custom radio"); return i >= 0 && g_on[i]; }
static void player_start(void) {
    if (!radio_wanted()) { lg("Radio: Custom radio is off (vipatch.txt Custom radio=0): player not started"); return; }
    mkdir(RADIO_DIR, 0777);
    if (player_running()) { lg("Radio: player already running"); return; }
    if (!music_present()) { lg("Radio: no music in " RADIO_DIR " or USB:/radio, player not started"); return; }
    radio_txt_volume((int)radvol_saved() * 10);
    to_loader(vi_radio_elf, vi_radio_elf_len, "vi-radio.elf (player, starts Off)");
}
static void player_cmd(const char *cmd);
/* game start: "stop" to the running player (it leaves its loop on C_STOP and its main returns = the process ends, lock
   port 9118 free), wait up to 2 s, then start the embedded player again: it rescans /data/vi-patch/radio + USB:/radio
   (new songs / USB sticks) and starts paused. */
static void player_restart(void) {
    if (player_running()) {
        player_cmd("stop");
        int64_t t = now_ms();
        while (player_running() && now_ms() - t < 2000) usleep(50000);
        lg("Radio: player %s after stop (%lld ms)", player_running() ? "STILL running" : "ended", (long long)(now_ms() - t));
    }
    player_start();
}
static void player_cmd(const char *cmd) {   /* UDP 127.0.0.1:9112 */
    int s = socket(AF_INET, SOCK_DGRAM, 0); if (s < 0) return;
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(9112); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(s, cmd, strlen(cmd), 0, (struct sockaddr *)&a, sizeof a); close(s);
}
static void radvol_tick(void) {
    if (!g_game || !row_here(OWNTOG_TITLE_10, joaat_l("vip_radio_vol"))) { g_rv_last = -1; return; }
    uint32_t v = 0;
    if (g_rv_last < 0) {                      /* first sight this launch: the saved value into the row */
        v = radvol_saved();
        if (phys_rw(g_base + OWNTOG_VAL_10, &v, 4, 1)) return;
        g_rv_last = (int)v; lg("Radio Volume row: restored %u (%u %%)", v, v * 10);
        return;
    }
    if (phys_rw(g_base + OWNTOG_VAL_10, &v, 4, 0)) return;
    if (v > 10) { v = 10; phys_rw(g_base + OWNTOG_VAL_10, &v, 4, 1); }
    if ((int)v == g_rv_last) return;
    /* guard (user 2026-12-03): a button press moves the row by 1. A jump (e.g. 7 -> 0, the game resetting the row) or 0 is
       not the player's choice: put the last value back. Lowest real value is 1 (10 %). */
    if (v == 0 || (int)v - g_rv_last > 1 || g_rv_last - (int)v > 1) {
        uint32_t keep = (uint32_t)g_rv_last;
        phys_rw(g_base + OWNTOG_VAL_10, &keep, 4, 1);
        lg("Radio Volume row: ignored %u (was %d: %s), kept %u", v, g_rv_last, v == 0 ? "0 not allowed" : "jump, not one step", keep);
        return;
    }
    g_rv_last = (int)v; radvol_save(v); radio_txt_volume((int)v * 10);
    char c[16]; snprintf(c, sizeof c, "vol %u", v * 10);
    int run = player_running();
    if (run) player_cmd(c);                   /* the player shows its own "volume N" notification */
    else notify("Radio volume %u%%", v * 10);
    lg("Radio Volume row: set %u (%u %%)%s", v, v * 10, run ? ", sent to the player" : ", player not running (radio.txt only)");
}
static long file_size(const char *p) { struct stat st; return stat(p, &st) ? 0 : (long)st.st_size; }
static int rc_rd(uint64_t a, void *v, size_t n) { return kernel_proc_copyout(g_pid, (intptr_t)a, v, n); }
static int rc_wr(uint64_t a, const void *v, size_t n) {
    uint8_t chk[0x18];
    if (kernel_proc_copyin(g_pid, (void *)v, (intptr_t)a, n)) return -1;
    if (n <= sizeof chk && (rc_rd(a, chk, n) || memcmp(chk, v, n))) return -2;
    return 0;
}
static int g_rc_state, g_rc_stable, g_rc_play; static long g_rc_off; static int64_t g_rc_t; static uint64_t g_rc_obj;
static void rc_launch(const char *cmd) {
    FILE *f = fopen(RADIO_DIR "/custom.txt", "w");
    if (!f) { lg("Radio: cannot write custom.txt"); g_rc_state = -1; return; }
    fprintf(f, "%s\n", cmd); fclose(f);
    g_rc_off = file_size(RC_LOG); g_rc_t = now_ms();
    char w[64]; snprintf(w, sizeof w, "radiocustom.elf (%s)", cmd);
    if (to_loader(radiocustom_elf, radiocustom_elf_len, w)) g_rc_state = -1;
}
static char *rc_log_part(void) {              /* custom.log written since the launch */
    static char b[16384]; b[0] = 0;
    FILE *f = fopen(RC_LOG, "r"); if (!f) return b;
    if (!fseek(f, g_rc_off, SEEK_SET)) { size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; }
    fclose(f); return b;
}
/* D5 (RADIO-SYSTEM.md sec. 9): the UI table [obj+0x8] (24 x 0x18 B {hash, UI key, icon key, ..}) has no spare room.
   Repurpose the entry of the non-wheel station 0xFD094486: +0 = RC_HASH, +4 = 0xFD094486 kept (the game's own text object,
   whose string the name capture overwrites with "Custom"), +8 = 0 (no icon).
   Skipped if not found or if that station is on the wheel now. Logged before / after. */
static void rc_ui_entry(uint64_t obj, uint32_t tpl_hash) {
    (void)tpl_hash;
    uint64_t tab = 0; uint16_t cnt = 0; uint32_t wheel = 0;
    rc_rd(obj + 0x8, &tab, 8); rc_rd(obj + 0x10, &cnt, 2); rc_rd(obj + 0x964, &wheel, 4);
    lg("Radio: UI table %llx count %u", (unsigned long long)tab, cnt);
    if (!tab || !cnt || cnt > 64 || wheel > 64) { lg("Radio: UI table / wheel not as expected: name entry skipped"); return; }
    static uint8_t t[64 * 0x18]; static uint64_t list[64];
    if (rc_rd(tab, t, (size_t)cnt * 0x18) || rc_rd(obj + 0x40, list, 8ull * wheel)) { lg("Radio: UI table unreadable: name entry skipped"); return; }
    for (uint32_t i = 0; i < wheel; i++) {
        uint64_t as = 0; uint32_t h = 0;
        if (list[i] && !rc_rd(list[i] + 0x368, &as, 8) && as && !rc_rd(as + 8, &h, 4) && h == 0xFD094486u) {
            lg("Radio: station fd094486 is on the wheel now (index %u): name entry skipped", i); return;
        }
    }
    for (int i = 0; i < cnt; i++) {
        uint32_t h; memcpy(&h, t + i * 0x18, 4);
        if (h == RC_HASH) { lg("Radio: UI table already has Custom (index %d)", i); return; }
    }
    for (int i = 0; i < cnt; i++) {
        uint32_t h; memcpy(&h, t + i * 0x18, 4);
        if (h != 0xFD094486u) continue;
        char hx[0x18 * 2 + 1];
        for (int k = 0; k < 0x18; k++) snprintf(hx + 2 * k, 3, "%02x", t[i * 0x18 + k]);
        lg("Radio: UI entry %d before: %s", i, hx);
        uint32_t ne[4] = { RC_HASH, 0xFD094486u, 0, 0 };    /* v4 (sec. 13): real key kept, icon key +8 = 0 (empty box) */
        int r = rc_wr(tab + (uint64_t)i * 0x18, ne, 16);
        uint8_t now[0x18] = {0}; rc_rd(tab + (uint64_t)i * 0x18, now, 0x18);
        for (int k = 0; k < 0x18; k++) snprintf(hx + 2 * k, 3, "%02x", now[k]);
        lg("Radio: UI entry %d after:  %s (rc %d)", i, hx, r);
        return;
    }
    lg("Radio: UI entry fd094486 not found: name entry skipped");
}
/* Name (RADIO-SYSTEM.md sec. 11-13, live-proven capture): the wheel only works with real game text objects. After the
   UI entry write, a one-shot capture cave (runs\radiosys\capture2.asm, 179 B at CAP_CAVE) is chained in front of the
   payload names cave: site 0x1F6B340 e93b050007909090 -> e9bb020007909090. When the wheel asks key 0xFD094486, the cave
   runs the original lookup and stores the object ptr (0xE7C7180), a hit count (0xE7C7188) and a copy (0xE7C7190).
   v2: the cave itself writes "Custom\0" into that object's string right away (same checks: vtable VA 0xA7B7D20, >= 7
   chars; counter 0xE7C718C), so the first wheel view already reads "Custom". rc_fast (250 ms) then re-checks (or writes
   it if the cave did not) and puts the site back to the payload names jump. Other keys go to the names cave as before. */
#define CAP_CAVE  0xE802300u     /* own memory block (was 0x8F6B600) */
#define CAP_RES   0xE7C7180u
#define CAP_SITE  0x1F6B340u
static const char CAP_HEX[] = "81fe864409fd7405e9739576fa4883ec08e8900000004883c408ff05684efcff488905594efcff4885c07479515231c9488b140850488d05544efcff488914085883c10883f93072e7488b1031c950488b040a52488d15654efcff4889040a5a5883c10883f94072e5488d0db059bbfb483908752e488b50084885d2742531c9803c0a00741dffc183f90772f3c7024375737466c742046f6dc6420600ff05e94dfcff5a59c3554889e541574156e9958f76f3";
static const uint8_t CAP_SITE_PAY[8] = { 0xe9, 0x3b, 0x05, 0x00, 0x07, 0x90, 0x90, 0x90 };   /* payload names jump */
static const uint8_t CAP_SITE_NEW[8] = { 0xe9, 0xbb, 0x6f, 0x89, 0x0c, 0x90, 0x90, 0x90 };   /* site -> CAP_CAVE */
static int g_rc_cap;                          /* 0 off, 1 waiting for the wheel, 2 done */
static void rc_cap_install(void) {
    uint8_t site[8], cave[179], cur[179];
    hexb(CAP_HEX, cave, sizeof cave);
    if (phys_rw(g_base + CAP_SITE, site, 8, 0) || memcmp(site, CAP_SITE_PAY, 8)) { lg("Radio: names site is not the payload names jump: name capture skipped"); return; }
    if (phys_rw(g_base + CAP_CAVE, cur, sizeof cur, 0)) { lg("Radio: capture cave area unreadable: name capture skipped"); return; }
    for (size_t i = 0; i < sizeof cur; i++) if (cur[i] && cur[i] != cave[i]) { lg("Radio: capture cave area 0x%x not free: name capture skipped", CAP_CAVE); return; }
    static const uint8_t z[0x80];
    if (phys_rw(g_base + CAP_RES, (void *)z, sizeof z, 1) || phys_rw(g_base + CAP_CAVE, cave, sizeof cave, 1) ||
        phys_rw(g_base + CAP_SITE, (void *)CAP_SITE_NEW, 8, 1)) { lg("Radio: capture install write failed"); phys_rw(g_base + CAP_SITE, (void *)CAP_SITE_PAY, 8, 1); return; }
    g_rc_cap = 1;
    lg("Radio: name capture in (site 0x%x -> 0x%x): waiting for the wheel to ask key fd094486", CAP_SITE, CAP_CAVE);
}
static void rc_cap_poll(void) {
    if (g_rc_cap != 1) return;
    uint32_t hits = 0; uint64_t obj = 0;
    if (phys_rw(g_base + CAP_RES + 8, &hits, 4, 0) || !hits) return;
    phys_rw(g_base + CAP_RES, &obj, 8, 0);
    phys_rw(g_base + CAP_SITE, (void *)CAP_SITE_PAY, 8, 1);   /* site back to the payload names jump first */
    g_rc_cap = 2;
    uint64_t vt = 0, str = 0; char old[64] = {0};
    if (!obj || rc_rd(obj, &vt, 8) || rc_rd(obj + 8, &str, 8) || !str || rc_rd(str, old, sizeof old - 1)) {
        lg("Radio: name capture: object %llx unreadable (hits %u), site restored", (unsigned long long)obj, hits); return;
    }
    size_t n = strnlen(old, sizeof old - 1);
    lg("Radio: name capture: object %llx vtable %llx string %llx \"%s\" (hits %u), site restored", (unsigned long long)obj,
       (unsigned long long)vt, (unsigned long long)str, old, hits);
    if (vt != g_base + 0xA7B7D20u - 0x400000u) { lg("Radio: name capture: not the expected text class: not written"); return; }
    if (!strncmp(old, "Custom", 7)) { lg("Radio: name text already \"Custom\""); return; }
    if (n < 7) { lg("Radio: name text too short (%u): not written", (unsigned)n); return; }
    static const char nw[7] = { 'C', 'u', 's', 't', 'o', 'm', 0 };
    lg("Radio: name text -> \"Custom\" rc %d", rc_wr(str, nw, 7));
}
/* after "Custom station added" in custom.log: D1 + D5 */
static void rc_after_add(const char *part) {
    uint64_t obj = 0; rc_rd(g_base + 0xDCEC6C0u, &obj, 8);
    uint32_t tpl_hash = 0; const char *p = strstr(part, "name hash ");   /* "template list[i] .. (N bytes, name hash xxxxxxxx)" */
    if (p) tpl_hash = (uint32_t)strtoul(p + 10, NULL, 16);
    uint32_t m1 = 0xFFFFFFFFu, was = 0;
    phys_rw(g_base + RC_CLONE + 0x624, &was, 4, 0);
    int r = phys_rw(g_base + RC_CLONE + 0x624, &m1, 4, 1);
    lg("Radio: D1 clone +0x624 %08x -> ffffffff (no physical slot) rc %d", was, r);
    if (obj && tpl_hash) { rc_ui_entry(obj, tpl_hash); rc_cap_install(); }
    else lg("Radio: no radio object / template hash in custom.log: name entry skipped");
}
static int ri_wanted(void); static void ri_unlock(uint64_t obj);
static void rc_tick(void) {
    if (!radio_wanted()) return;
    {   /* every 30 s: the Custom radio guards (D4 random pick 0xE7C6F3C, next-skip 0xE7C6F50) */
        static int64_t next;
        if (now_ms() >= next) {
            uint32_t r = 0, n = 0;
            if (g_game && next && !phys_rw(g_base + 0xE7C6F3Cu, &r, 4, 0) && !phys_rw(g_base + 0xE7C6F50u, &n, 4, 0))
                lg("Radio: guards: random pick %u, next-skip %u", r, n);
            next = now_ms() + 30000;
        }
    }
    if (g_own_pending) return;               /* its caves live in the own memory block: made first */
    if (!g_own) { if (g_rc_state >= 0) { lg("Radio: own memory block not in the game: Custom radio off this game"); g_rc_state = -1; } return; }
    if (g_rc_state < 0) return;
    uint64_t obj = 0; uint32_t count = 0, wheel = 0; uint64_t ped = 0;
    rc_rd(g_base + 0xDCEC6C0u, &obj, 8);
    if (obj) { rc_rd(obj + 0x840, &count, 4); rc_rd(obj + 0x964, &wheel, 4); }
    if (g_rc_state == 2) {                   /* re-run when the radio list was rebuilt without Custom */
        static uint64_t list[256]; int found = 0;
        if (obj && count >= 1 && count <= 255 && !rc_rd(obj + 0x40, list, 8ull * count))
            for (uint32_t i = 0; i < count; i++) if (list[i] == g_base + RC_CLONE) { found = 1; break; }
        if (!found && obj && count == 141 && wheel == 22) { lg("Radio: radio list rebuilt without Custom: setting it up again"); g_rc_state = 0; g_rc_stable = 0; }
        return;
    }
    if (g_rc_state == 0) {                   /* wait: radio list built and stable for 10 s (read only) */
        {   /* hot swap: the payload attached to a game that already has Custom in its list -> no re-add */
            static uint64_t list[256]; int found = 0;
            if (obj && count >= 1 && count <= 255 && !rc_rd(obj + 0x40, list, 8ull * count))
                for (uint32_t i = 0; i < count; i++) if (list[i] == g_base + RC_CLONE) { found = 1; break; }
            if (found) {
                lg("Radio: Custom already in the station list (count %u, wheel %u): no add, name capture + player control", count, wheel);
                rc_ui_entry(obj, 0); rc_cap_install();
                g_rc_state = 2; g_rc_play = 0;
                return;
            }
        }
        rc_rd(g_base + 0xDCDBCB0u, &ped, 8);
        /* inject mode: a game where Custom (the hidden station) is already unlocked has 23 wheel stations */
        if (!obj || count != 141 || (wheel != 22 && !(wheel == 23 && ri_wanted())) || !ped || obj != g_rc_obj) { g_rc_obj = obj; g_rc_stable = 0; return; }
        if (++g_rc_stable < 10) return;
        if (!music_present()) { lg("Radio: no music, Custom station not added"); g_rc_state = -1; return; }
        if (ri_wanted()) { lg("Radio: radio list stable (141 / 22): inject mode, hidden station unlock (no clone)"); ri_unlock(obj); g_rc_state = 2; g_rc_play = 0; return; }
        lg("Radio: radio list stable (141 / 22): radiocustom add");
        g_rc_state = 1; rc_launch("add");
        return;
    }
    const char *part = rc_log_part();        /* state 1: add runs */
    if (strstr(part, "Custom station added")) { lg("Radio: add reports Custom added"); rc_after_add(part); g_rc_state = 2; g_rc_play = 0; }
    else if (strstr(part, "done rc ")) { lg("Radio: add ended without adding Custom (see custom.log): not set up this game"); g_rc_state = -1; }
    else if (now_ms() - g_rc_t > 180000) { lg("Radio: add gave no result in 180 s (see custom.log): not set up this game"); g_rc_state = -1; }
}
/* Radio combo (user 2026-12-01): while our music plays (D3 true), L3 + D-pad Right = next song, L3 + D-pad Left = previous
   song. Pad 0 = eboot + 0xE063630, held bits u32 +0x30: L3 0x200, Right 0x2000, Left 0x8000 (GYRO.md, console-verified).
   Polled every 50 ms by game_loop while playing; acts on the press edge. Read only. */
#define PAD0_HELD 0xE063660u
static uint32_t g_pad_last;
/* R2 / L2 with the radio wheel open on Custom = next / previous song (the wheel's own L1 / R1 change station). From
   lowbit's viradio (PR #122, live-checked there): pad held R2 0x2, L2 0x1. Radio wheel open (issue #139, by lowbit, PR #174:
   the weapon wheel and slow-motion abilities set the same slow time bit 0x04 of 0xADB71AC, so R2 / L2 / L3 acted there
   too): bit 0x04 AND the radio wheel's own station callback is registered on the radio (radio_wheel_open, below). Custom
   highlighted: the wheel's newest entry is Custom's (wheel_custom_entry, below); and the radio is tuned to it:
   [radio+0xF68] == Custom, radio on (+0x1008 == 1) with a playing emitter (+0xF90), game not paused (0xADB71AD == 0).
   Press edge only; R2 / L2 (gas / brake in cars) do nothing outside that. Game-audio Custom only. */
#define RVA_TIMEFLAGS 0xADB71ACu
/* Radio wheel open (lowbit, PR #174, console 2026-12-04). Scripts register station callbacks on the radio with native
   0x6ACC3C0: radio object +0xD78 is their list (+0x10 u32 capacity, +0x14 u32 count, +0x18 entries), an entry is
   {vtable, +0x8 i32 kind (1), +0xC u32 script thread, +0x10 u32 function handle, +0x14 i32 registration id}. The radio
   wheel's script registers its callback in the frame the wheel opens and removes it in the frame it closes (all tabs,
   cars and on foot); none in the weapon wheel, the phone, the pause menu or the map. The entry must be the wheel's: its
   function handle (0x80000000 | heap << 28 | index << 4 | type, resolved like the game's 0x45A2A70: the heap's context is
   one of the three at 0xABC28B8 with +0x17E8 == heap, its handle table of that type {u64 base, u32 capacity, u32 stride}
   at +0x15A8 + type * 0x40, the slot's low 56 bits point to the object) names a script delegate: +0x8 type descriptor
   0xA2AD150, +0x10 0, +0x18 u32 function reference = 0x0010A92E for the radio wheel. The registration id is remembered
   while the wheel stays open. Read only; any read that fails or does not fit = not the radio wheel. */
#define RO_CALLBACKS  0xD88u                  /* radio object: station callback list, {u32 capacity, u32 count, u64 entries} */
#define RW_CB_VT      0xA2EE5A8u              /* vtable of a callback entry */
#define RW_CB_FN      0x0010A92Eu             /* function reference of the radio wheel script's station callback */
#define SCR_HEAPS     0xABC28B8u              /* the three script heap contexts */
#define SCR_DELEGATE  0xA2AD150u              /* type descriptor of a script delegate */
static uint32_t g_rw_cb;                      /* registration id of the radio wheel's callback while it is open; 0 = closed */
static int g_rw_note;                         /* log lines written this game: 1 = wheel found, 2 = another script's callback */
static uint32_t cb_function(uint32_t h) {     /* the script function a callback's handle runs; 0 = none / not read */
    uint64_t ctx[3] = {0}, slot = 0, d[4] = {0}; uint32_t heap = 0, idx = (h >> 4) & 0xFFFF;
    struct { uint64_t base; uint32_t cap, stride; } t = {0};
    if (!(h & 0x80000000u) || rc_rd(g_base + SCR_HEAPS, ctx, sizeof ctx)) return 0;
    for (int i = 0; i < 3; i++) {
        if (!ctx[i] || rc_rd(ctx[i] + 0x17E8, &heap, 4) || heap != ((h >> 28) & 7)) continue;
        if (rc_rd(ctx[i] + 0x15A8 + (h & 0xF) * 0x40ull, &t, sizeof t) || !t.base || t.stride != 8 || idx >= t.cap ||
            rc_rd(t.base + idx * 8ull, &slot, 8)) return 0;
        slot &= 0x00FFFFFFFFFFFFFFull;
        if (!slot || rc_rd(slot, d, sizeof d) || d[1] != g_base + SCR_DELEGATE || d[2]) return 0;
        return (uint32_t)d[3];
    }
    return 0;
}
static int radio_wheel_open(uint64_t ro) {
    struct { uint32_t cap, count; uint64_t arr; } l = {0};
    struct { uint64_t vt; int32_t kind; uint32_t thread, fn, id; } e;
    uint64_t ent[16];
    if (rc_rd(ro + RO_CALLBACKS, &l, sizeof l) || !l.count || l.count > 16 || l.count > l.cap || !l.arr || rc_rd(l.arr, ent, l.count * 8ull)) return 0;
    for (uint32_t i = 0; i < l.count; i++) {
        if (!ent[i] || rc_rd(ent[i], &e, sizeof e) || e.vt != g_base + RW_CB_VT || e.kind != 1 || !e.id) continue;
        if (e.id == g_rw_cb) return 1;
        uint32_t fn = cb_function(e.fn);
        if (fn == RW_CB_FN) {
            if (!(g_rw_note & 1)) { g_rw_note |= 1; lg("Radio: radio wheel open: its station callback is registered (id %u, function %08x)", e.id, fn); }
            g_rw_cb = e.id; return 1;
        }
        if (!(g_rw_note & 2)) { g_rw_note |= 2; lg("Radio: station callback %u is not the radio wheel's (function %08x, handle %08x): left out", e.id, fn, e.fn); }
    }
    return 0;
}
static uint64_t g_ri_st;                      /* the unlocked Custom station (radio inject, set in ri_unlock) */
static int g_rw_entry = -1;                   /* the radio wheel's highlighted entry; -1 = wheel closed / not known yet */
static int wheel_custom_entry(void);
static int wheel_on_custom(void) {
    uint8_t tf[2] = {0}, on = 0; uint64_t ro = 0, cur = 0, em = 0;
    if (!g_ri_st || rc_rd(g_base + RVA_TIMEFLAGS, tf, 2) || !(tf[0] & 0x04) || tf[1] || rc_rd(g_base + 0xDCEC6C0u, &ro, 8) || !ro ||
        !radio_wheel_open(ro)) { g_rw_entry = -1; g_rw_cb = 0; return 0; }
    int hl = wheel_custom_entry();            /* every poll while open: it follows the wheel's events */
    if (rc_rd(ro + 0xF68, &cur, 8) || rc_rd(ro + 0xF90, &em, 8) || rc_rd(ro + 0x1008, &on, 1)) return 0;
    return hl && cur == g_ri_st && on == 1 && em;
}
/* folders in Custom (issues #131 / #149): state shared by rc_pad and the icon code below */
#define FIC_MAX 16
static int g_fic_n = 1, g_fic_i, g_fic_songs[FIC_MAX], g_fic_cover[FIC_MAX], g_fold, g_ip_pinned, g_ip_px;  /* g_ip_px: folder whose pixels the picture holds */
static uint64_t g_fic_img[FIC_MAX], g_fic_tex[FIC_MAX], g_fic_ui[FIC_MAX];   /* image, grcTexture, UI texture per folder */
static char g_fic_name[FIC_MAX][64];       /* folder names from folders.txt (for last-folder.txt) */
static void ip_folder_changed(void);
static void fic_save(void) {                 /* remember the folder for the next game start (user 2026-12-04) */
    FILE *f = fopen(RADIO_DIR "/last-folder.txt", "w");
    if (f) { fprintf(f, "%s\n", g_fic_name[g_fold]); fclose(f); }
}
static void rc_pad(void) {
    if (!g_game || g_rc_state != 2 || !g_rc_play) { g_pad_last = 0; return; }
    uint32_t h = 0;
    if (rc_rd(g_base + PAD0_HELD, &h, 4)) return;
    static int64_t wheel_seen;
    int64_t now = now_ms();
    int open = wheel_on_custom();             /* the radio wheel itself, not the weapon wheel (#174) */
    if (open) wheel_seen = now;
    int in_wheel = wheel_seen && now - wheel_seen <= 300;
    /* L3 with the wheel open on Custom = next folder, wrapping round (folders in Custom, issues #131 / #149). User
       2026-12-04: the wheel is held open with D-pad Left, so R3 there = R3 + Left = Freecam; L3 instead. The L3 + D-pad
       song skip is off while the wheel is open (L3 + the held Left would also be "previous song"). */
    if (in_wheel) {
        if ((h & 0x200) && !(g_pad_last & 0x200) && g_fic_n > 1) {
            int k = g_fold;
            for (int i = 0; i < g_fic_n; i++) { k = (k + 1) % g_fic_n; if (g_fic_songs[k]) break; }
            if (k != g_fold) {
                char c[24]; snprintf(c, sizeof c, "folder %d", k);
                player_cmd(c); g_fold = k; ip_folder_changed(); fic_save();
                lg("Radio: wheel open on Custom: L3: folder %d", k);
            }
        }
    } else {
        /* L3 + D-pad Right / Left = next / previous song, as in 1.9.2 */
        int nx = (h & 0x2200) == 0x2200, pv = (h & 0x8200) == 0x8200;
        int was_nx = (g_pad_last & 0x2200) == 0x2200, was_pv = (g_pad_last & 0x8200) == 0x8200;
        if (nx && !was_nx) { player_cmd("next"); lg("Radio: L3 + Right: next song"); }
        if (pv && !was_pv) { player_cmd("prev"); lg("Radio: L3 + Left: previous song"); }
    }
    /* R2 0x2 / L2 0x1 (console-measured: held words 0x8002 / 0x8001 with the wheel open).
       Issue #146 (R2 needed 2-3 presses): wheel_on_custom() measures the game clock rate over the time since its last
       call, and it was only called on a press -> the first press averaged over normal-speed gameplay (rate ~1 = "wheel not
       open") and was dropped; the next press 250 ms later worked. Now it runs every poll (rate always fresh) and a press
       counts if the wheel was open on Custom within the last 300 ms. A press = one trigger held 2 polls OR a quick tap
       (one trigger for 1 poll, then released). After a skip both triggers must be up for 150 ms (analog flicker gave
       prev + next pairs), plus 400 ms between skips. */
    static uint32_t trig; static int trig_n, trig_done, trig_in; static int64_t trig_lock, trig_up;
    uint32_t t = h & 3; int fire = 0; uint32_t which = 0;
    if (t == 1 || t == 2) {
        if (t == trig) trig_n++; else { trig = t; trig_n = 1; trig_in = open; }   /* #174: the press began in the radio wheel */
        trig_up = 0;
        if (trig_n == 2 && !trig_done) { fire = 1; which = t; }
    } else {
        if (!t && trig && trig_n == 1 && !trig_done) { fire = 1; which = trig; }   /* quick tap, already released */
        if (!t) { if (!trig_up) trig_up = now; if (now - trig_up >= 150) trig_done = 0; } else trig_up = 0;
        trig = 0; trig_n = 0;
    }
    if (fire && now >= trig_lock && trig_in) {
        int r2 = which == 2;
        player_cmd(r2 ? "next" : "prev");
        trig_lock = now + 400; trig_done = 1;
        lg("Radio: wheel open on Custom: %s: %s song", r2 ? "R2" : "L2", r2 ? "next" : "previous");
    }
    g_pad_last = h;
}
/* Radio inject (RADIO-INJECT.md), default when Custom radio is on (tv.txt = old TV path): our songs through the game's own wave
   player. Cave runs/radioinject/ri.c (591 B at RI_CAVE) = slot 0 of the wave player vtable (RVA 0xA395598, original
   GenerateFrame 0x6049F0). State bss 0xE7C6E00 (struct RS in ri.c): +0 game malloc, +0x18 target station sound id,
   +0x20 gain, +0x2C "IRAD". The player (vi-radio.elf, inject mode) fills the ring the cave allocates.
   T1 (console-proven 2026-12-01): any car station. T2: Custom = the real hidden station 0xFD094486 ("Thrillbilly", list
   index 40) unlocked onto the wheel (asset +0x1 flags &= ~0x30, asset +0xC order = last, radio +0x978 = 1 list changed);
   target = its sound id (station +0x8, 52 live). No radiocustom clone in this mode. */
#include "ri_cave.h"
#define RI_CAVE  0xE802800u     /* own memory block (was 0x8F6B9A0) */
#define RI_ST    0xE7C6E00u
#define RI_VT    0xA395598u
#define RI_GENF  0x6049F0u
#define RI_MAGIC 0x44415249u
static int g_ri;                              /* 0 not yet, 1 installed, -1 off / failed (this game) */
static uint64_t g_ri_malloc;
static uint32_t g_ri_target = 0xFFFF;
static uint64_t g_ri_st;                      /* the unlocked hidden station (T2) */
static uint64_t g_ri_iconkey;                 /* Custom's wheel icon key (the donor's), 0 = none */
#define RI_HASH 0xFD094486u
#define RI_ICON_DONOR 0x914C61B6u                 /* hidden station whose wheel icon Custom borrows (lowbit's choice) */
#define RI_FX_REF 0x0020283Cu                     /* the hidden station's effect reference (asset +0x2C), 01.002.001 */
static int ri_wanted(void) { return access(RADIO_DIR "/tv.txt", F_OK) != 0; }   /* default; tv.txt = old ShellUI TV path */
/* T2: unlock the hidden station onto the wheel; UI entry icon key cleared (empty box), name via the capture ("Custom") */
static void ri_unlock(uint64_t obj) {
    static uint64_t list[256]; uint32_t count = 0, wheel = 0;
    rc_rd(obj + 0x840, &count, 4); rc_rd(obj + 0x964, &wheel, 4);
    if (!count || count > 256 || rc_rd(obj + 0x40, list, 8ull * count)) { lg("Radio inject: station list unreadable"); return; }
    uint32_t maxo = 0; uint64_t st = 0, as = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t a = 0; uint32_t h = 0, o = 0;
        if (!list[i] || rc_rd(list[i] + 0x368, &a, 8) || !a || rc_rd(a + 8, &h, 4)) continue;
        if (i < wheel && h != RI_HASH && !rc_rd(a + 0xC, &o, 4) && o > maxo && o < 1000000) maxo = o;
        if (h == RI_HASH) { st = list[i]; as = a; lg("Radio inject: hidden station %08x at index %u (%s), station %llx asset %llx", h, i,
                                                     i < wheel ? "on the wheel" : "hidden", (unsigned long long)st, (unsigned long long)as); }
    }
    if (!st) { lg("Radio inject: station %08x not in the list", RI_HASH); return; }
    uint32_t fl = 0, ord = 0; rc_rd(as + 1, &fl, 4); rc_rd(as + 0xC, &ord, 4);
    uint32_t nfl = fl & ~0x30u, nord = maxo + 1000; uint8_t one = 1;
    int r = 0;
    if (nfl != fl) r |= rc_wr(as + 1, &nfl, 4);
    if (ord <= maxo) r |= rc_wr(as + 0xC, &nord, 4); else nord = ord;
    r |= rc_wr(obj + 0x978, &one, 1);
    lg("Radio inject: unlock flags %08x -> %08x, order %u -> %u (wheel max %u), list changed rc %d", fl, nfl, ord, nord, maxo, r);
    /* Stereo (issue #160, by lowbit, PR #172): the station's settings name an effect (asset +0x2C; 139 of the 141 stations
       have none) that the game puts on the station's stereo submix each time the radio starts it, and that effect plays its
       left input on both sides: our right channel was lost after the wave player. No effect = stereo, like any game
       station. Only the known reference is cleared; anything else is left as it is. */
    uint32_t fx = 0, nofx = 0xFFFFFFFFu;
    if (rc_rd(as + 0x2C, &fx, 4)) lg("Radio inject: station effect unreadable: left alone (Custom stays mono)");
    else if (fx == RI_FX_REF) lg("Radio inject: station effect %08x -> none (stereo) rc %d", fx, rc_wr(as + 0x2C, &nofx, 4));
    else if (fx != nofx) lg("Radio inject: station effect %08x is not the known one: left alone", fx);
    g_ri_st = st;
    /* UI entry of the station ([obj+8], 0x18 B {hash, text key, u64 icon keys, ..}): icon keys +8 = the donor station's
       (RI_ICON_DONOR, a station that is not on the wheel), else 0 = empty box. Idea from lowbit's viradio (PR #122). */
    uint64_t tab = 0; uint16_t cnt = 0; int ci = -1; uint64_t dk = 0;
    rc_rd(obj + 0x8, &tab, 8); rc_rd(obj + 0x10, &cnt, 2);
    for (int i = 0; tab && i < cnt && i < 64; i++) {
        uint32_t h = 0;
        if (rc_rd(tab + (uint64_t)i * 0x18, &h, 4)) continue;
        if (h == RI_HASH) ci = i;
        else if (h == RI_ICON_DONOR) rc_rd(tab + (uint64_t)i * 0x18 + 8, &dk, 8);
    }
    for (uint32_t i = 0; dk && i < wheel && i < count; i++) {   /* the donor must not be on the wheel itself */
        uint64_t a = 0; uint32_t h = 0;
        if (list[i] && !rc_rd(list[i] + 0x368, &a, 8) && a && !rc_rd(a + 8, &h, 4) && h == RI_ICON_DONOR) { dk = 0; lg("Radio inject: icon donor %08x is on the wheel: no icon", RI_ICON_DONOR); }
    }
    if (ci >= 0) {
        uint64_t ik = 0; rc_rd(tab + (uint64_t)ci * 0x18 + 8, &ik, 8);
        g_ri_iconkey = dk;
        lg("Radio inject: UI entry %d icon key %llx -> %llx (donor %08x) rc %d", ci, (unsigned long long)ik, (unsigned long long)dk,
           RI_ICON_DONOR, ik != dk ? rc_wr(tab + (uint64_t)ci * 0x18 + 8, &dk, 8) : 0);
    }
    rc_cap_install();                                         /* name text of 0xFD094486 -> "Custom" when the wheel asks */
}
static int ri_state_write(void) {             /* fields the payload owns; ring / positions stay */
    uint32_t ver = 0; phys_rw(g_base + RI_ST + 0x2C, &ver, 4, 0);
    if (ver != RI_MAGIC) { static const uint8_t z[0x80]; if (phys_rw(g_base + RI_ST, (void *)z, sizeof z, 1)) return -1; }
    float gn = 1.0f / 32768.0f; uint32_t m = RI_MAGIC;
    return phys_rw(g_base + RI_ST, &g_ri_malloc, 8, 1) | phys_rw(g_base + RI_ST + 0x18, &g_ri_target, 4, 1) |
           (ver != RI_MAGIC ? phys_rw(g_base + RI_ST + 0x20, &gn, 4, 1) : 0) | phys_rw(g_base + RI_ST + 0x2C, &m, 4, 1);
}
static void ri_install(void) {
    if (!ri_wanted()) { g_ri = -1; return; }
    static const char *const libs[] = { "libSceLibcInternal.sprx", "libc.prx", "libSceLibcInternal.prx" };
    uint32_t h = 0; intptr_t m = 0; const char *lib = "";
    for (int i = 0; i < 3 && !m; i++) if (!kernel_dynlib_handle(g_pid, libs[i], &h) && h) { m = kernel_dynlib_dlsym(g_pid, h, "malloc"); lib = libs[i]; }
    if (!m) { lg("Radio inject: malloc not found in the game: off"); g_ri = -1; return; }
    g_ri_malloc = (uint64_t)m;
    uint64_t slot = 0, cave_va = g_base + RI_CAVE;
    if (phys_rw(g_base + RI_VT, &slot, 8, 0) || (slot != g_base + RI_GENF && slot != cave_va)) {
        lg("Radio inject: wave player slot reads %llx (want %llx): other game build, off", (unsigned long long)slot,
           (unsigned long long)(g_base + RI_GENF)); g_ri = -1; return;
    }
    static uint8_t cave[RI_CAVE_LEN], cur[RI_CAVE_LEN];
    hexb(RI_CAVE_HEX, cave, RI_CAVE_LEN);
    if (phys_rw(g_base + RI_CAVE, cur, RI_CAVE_LEN, 0)) { lg("Radio inject: cave area unreadable: off"); g_ri = -1; return; }
    if (memcmp(cur, cave, RI_CAVE_LEN)) {
        for (int i = 0; i < RI_CAVE_LEN; i++) if (cur[i]) { lg("Radio inject: cave area 0x%x not free: off", RI_CAVE); g_ri = -1; return; }
        if (phys_rw(g_base + RI_CAVE, cave, RI_CAVE_LEN, 1) || phys_rw(g_base + RI_CAVE, cur, RI_CAVE_LEN, 0) || memcmp(cur, cave, RI_CAVE_LEN)) {
            lg("Radio inject: cave write failed: off"); g_ri = -1; return;
        }
    }
    if (ri_state_write()) { lg("Radio inject: state write failed: off"); g_ri = -1; return; }
    if (slot != cave_va && (phys_rw(g_base + RI_VT, &cave_va, 8, 1) || phys_rw(g_base + RI_VT, &slot, 8, 0) || slot != cave_va)) {
        lg("Radio inject: wave player slot write failed: off"); g_ri = -1; return;
    }
    g_ri = 1;
    lg("Radio inject: on (music through the game's own radio): malloc %llx (%s), cave %llx in wave player slot %llx",
       (unsigned long long)m, lib, (unsigned long long)cave_va, (unsigned long long)(g_base + RI_VT));
}
/* No song line under Custom (as in 1.9; user 2026-12-01: our song name is parked, RADIO-INJECT.md sec. 5). The game's
   "current track of a station" 0x1B482B0 answers NULL (no track) for Custom: 20-byte cave RI_BLANK compares rdi with the
   unlocked station pointer (bss RI_BLANK_ST, written here) and otherwise chains to the notrack cave 0xE802170
   (Custom radio group: site 0x1B482B0 -> 0xE802170). All 19 callers handle NULL. */
#define RI_BLANK    0xE802400u     /* own memory block (was 0x8F6AFE0) */
#define RI_BLANK_ST 0xE7C6E78u
#define NOTRACK_SITE 0x1B482B0u
/* v2 (37 B, runs/radiomulti/blank2/blank2.asm): also NULL for the live label hop station (own RI_BLANK_HOP, 0 = none), so
   the hop never shows that station's own song title under Custom (flicker, console 2026-12-03) */
#define RI_BLANK_HOP 0xE802438u
static const uint8_t RI_BLANK_CODE[37] = { 0x48, 0x8b, 0x05, 0x71, 0x4a, 0xfc, 0xff, 0x48, 0x39, 0xc7, 0x74, 0x11, 0x48, 0x8b, 0x05,
                                           0x25, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x08, 0x48, 0x39, 0xc7, 0x75, 0x03, 0x31,
                                           0xc0, 0xc3, 0xe9, 0x4b, 0xfd, 0xff, 0xff };
static const uint8_t NOTRACK_JMP[7] = { 0xe9, 0xbb, 0x9e, 0xcb, 0x0c, 0x90, 0x90 };   /* Custom radio group: site -> notrack cave 0xE802170 */
static const uint8_t RI_BLANK_JMP[7] = { 0xe9, 0x4b, 0xa1, 0xcb, 0x0c, 0x90, 0x90 };  /* site -> RI_BLANK */
static int g_ri_blank;                        /* 0 not yet, 1 in, -1 off */
static void ri_song(void) {
    if (!g_ri_st) return;
    uint64_t cur = 0;
    if (!phys_rw(g_base + RI_BLANK_ST, &cur, 8, 0) && cur != g_ri_st) phys_rw(g_base + RI_BLANK_ST, &g_ri_st, 8, 1);   /* also after the bss clear */
    if (g_ri_blank) return;
    g_ri_blank = -1;
    uint8_t site[7], c[sizeof RI_BLANK_CODE];
    if (phys_rw(g_base + NOTRACK_SITE, site, 7, 0)) return;
    if (!memcmp(site, RI_BLANK_JMP, 7)) { g_ri_blank = 1; return; }
    if (memcmp(site, NOTRACK_JMP, 7)) { lg("Radio inject: track site is not the Custom radio jump: song line not blanked"); return; }
    if (phys_rw(g_base + RI_BLANK, c, sizeof c, 0)) return;
    if (memcmp(c, RI_BLANK_CODE, sizeof c)) {
        for (size_t i = 0; i < sizeof c; i++) if (c[i]) { lg("Radio inject: blank cave area not free: song line not blanked"); return; }
        if (phys_rw(g_base + RI_BLANK, (void *)RI_BLANK_CODE, sizeof c, 1) || phys_rw(g_base + RI_BLANK, c, sizeof c, 0) ||
            memcmp(c, RI_BLANK_CODE, sizeof c)) { lg("Radio inject: blank cave write failed"); return; }
    }
    if (phys_rw(g_base + NOTRACK_SITE, (void *)RI_BLANK_JMP, 7, 1)) { lg("Radio inject: track site write failed"); return; }
    g_ri_blank = 1;
    lg("Radio inject: no song line under Custom (site 0x%x -> 0x%x, station %llx)", NOTRACK_SITE, RI_BLANK, (unsigned long long)g_ri_st);
}
/* Song in the wheel label (idea and method from lowbit's viradio, PR #122, adapted to the game-audio Custom radio):
   Custom's name on the wheel is the game text object of key 0xFD094486 ({vtable VA 0xA7B7D20, char*}, captured by
   rc_cap_install / rc_cap_poll at CAP_RES). Its string pointer goes to one of two buffers of ours in free bss, used in
   turn so the game never reads a half-written text: "Custom~n~<song>" while the radio is on (~n~ = the game's line
   break), "Custom" when off. The song name is the staging text vi-radio.elf writes (0xE7C6CC0). The wheel builds the
   label when its selection changes, so a new song shows the next time the wheel moves onto Custom.
   First wheel view: the object has been at VA 0x80616726D10 on every launch (lowbit); while the capture waits, it is
   checked (class + the rest of "Thrillbilly Mud Club Radio") and filled into the capture slot, so rc_cap_poll finishes
   before anyone opens the wheel. Not that object: the capture waits for the wheel as before. */
#define RI_STG     0xE7C6CC0u                    /* song name, written by vi-radio.elf */
#define RI_LBL_A   0xE7C6D80u
#define RI_LBL_B   0xE7C6E80u
#define RI_LBL_N   0x80u
#define RI_LBL_OBJ 0x80616726D10ull
static uint64_t g_lbl_obj, g_lbl_orig; static char g_lbl_last[RI_LBL_N]; static int g_lbl_pre, g_lbl_on;
static int g_lv_req; static int64_t g_lv_req_t; static char g_lv_prev[RI_LBL_N];   /* live label: the text changed (lv_tick) */
static void ri_label(void) {
    if (g_rc_cap == 1 && !g_lbl_pre) {             /* first view: fill the capture slot ourselves (lowbit) */
        uint32_t hits = 0; uint64_t vt = 0, str = 0; char tail[20] = {0};
        g_lbl_pre = -1;
        if (!phys_rw(g_base + CAP_RES + 8, &hits, 4, 0) && !hits && !rc_rd(RI_LBL_OBJ, &vt, 8) && vt == g_base + 0xA7B7D20u - 0x400000u &&
            !rc_rd(RI_LBL_OBJ + 8, &str, 8) && str && !rc_rd(str + 7, tail, 19) && !memcmp(tail, "illy Mud Club Radio", 19)) {
            uint64_t o = RI_LBL_OBJ; uint32_t one = 1;
            if (!phys_rw(g_base + CAP_RES, &o, 8, 1) && !phys_rw(g_base + CAP_RES + 8, &one, 4, 1)) { g_lbl_pre = 1; lg("Radio inject: name object %llx filled in before the first wheel view", (unsigned long long)o); }
        } else lg("Radio inject: name object not at %llx this time: the capture waits for the wheel", (unsigned long long)RI_LBL_OBJ);
    }
    if (g_rc_cap != 2) return;
    uint64_t obj = 0, vt = 0, str = 0, a = g_base + RI_LBL_A, b = g_base + RI_LBL_B;
    if (phys_rw(g_base + CAP_RES, &obj, 8, 0) || !obj || rc_rd(obj, &vt, 8) || vt != g_base + 0xA7B7D20u - 0x400000u || rc_rd(obj + 8, &str, 8) || !str) return;
    int mine = str == a || str == b;
    if (obj != g_lbl_obj) { g_lbl_obj = obj; g_lbl_orig = 0; g_lbl_last[0] = 0; }
    if (!mine) {   /* take the object only while it still holds the hidden station's own name: if the game reused it for
                      another text (mixed wheel names, user 2026-12-03), writing would put "Custom" on that other name */
        static const char want[] = "Thrillbilly Mud Club Radio"; char cur[sizeof want] = {0}; static uint64_t warned;
        int rr = rc_rd(str, cur, sizeof want - 1);   /* its own name, or "Custom" written into it in place (rc_cap_poll) */
        if (rr || (memcmp(cur, want, sizeof want - 1) && memcmp(cur, "Custom\0illy Mud Club Radio", sizeof want - 1))) {
            if (warned != str) {
                warned = str;
                for (size_t i = 0; i < sizeof cur - 1; i++) if ((unsigned char)cur[i] < 0x20) cur[i] = '.';
                lg("Radio inject: wheel label object %llx now holds \"%s\" (string %llx): not Custom's, left alone", (unsigned long long)obj, cur, (unsigned long long)str);
            }
            return;
        }
        g_lbl_orig = str; g_lbl_last[0] = 0;
        lg("Radio inject: wheel label object %llx (string %llx)", (unsigned long long)obj, (unsigned long long)str);
    }
    /* radio on (any station, like the game's stations) held 0.5 s, and a song name from the player */
    uint64_t ro = 0; uint8_t on = 0; char song[128] = {0}, t[RI_LBL_N], now[RI_LBL_N];
    rc_rd(g_base + 0xDCEC6C0u, &ro, 8); if (ro) rc_rd(ro + 0x1008, &on, 1);
    static int seen; static int64_t seen_t;
    if (on != seen) { seen = on; seen_t = now_ms(); }
    if (now_ms() - seen_t >= 500) g_lbl_on = seen == 1;
    phys_rw(g_base + RI_STG, song, sizeof song - 1, 0);
    if (g_lbl_on && song[0]) {                     /* R2 / L2 hint with the game's own glyphs (lowbit's label) */
        static const char hint[] = "~n~~n~~INPUT_SCRIPT_LT~ ~INPUT_SCRIPT_RT~ Skip song";   /* empty line: buttons apart from the song */
        /* the player writes the lines itself (<= 80 bytes): station or folder ~n~ title [~n~ artist]; an older player
           wrote one line "Artist - Title" without a ~n~, then "Custom" goes on top as before */
        int lines = strstr(song, "~n~") != NULL;
        size_t room = RI_LBL_N - 1 - (lines ? 0 : 9) - (sizeof hint - 1), n = strnlen(song, sizeof song - 1);
        if (n > room) { n = room; while (n && ((unsigned char)song[n] & 0xC0) == 0x80) n--; while (n && song[n - 1] == '~') n--; }
        song[n] = 0;
        snprintf(t, sizeof t, lines ? "%s%s" : "Custom~n~%s%s", song, hint);
    } else snprintf(t, sizeof t, "Custom");
    size_t l = strlen(g_lbl_last) + 1;                 /* the bss clear or the capture cave wrote over our text: again */
    if (mine && g_lbl_last[0] && (rc_rd(str, now, l) || memcmp(now, g_lbl_last, l))) g_lbl_last[0] = 0;
    if (!strcmp(t, g_lbl_last)) return;
    uint64_t buf = str == a ? b : a;
    if (phys_rw(buf, t, strlen(t) + 1, 1) || rc_wr(obj + 8, &buf, 8)) { lg("Radio inject: wheel label write failed"); return; }
    strcpy(g_lbl_last, t);
    if (mine) phys_rw(str, t, strlen(t) + 1, 1);      /* the old buffer too: a view still holding the old pointer shows the
                                                          new song, not the previous one (flicker, console 2026-12-03) */
    lg("Radio inject: wheel label \"%s\"", t);
    /* live label v3: only a new SONG starts a hop (both texts carry a song); "Custom" <-> "Custom~n~song" (the radio
       switching off/on while the player scrolls the wheel) never does (console 2026-12-03: hops during scrolling) */
    if (g_lv_prev[0] && strcmp(t, g_lv_prev) && strstr(t, "~n~") && strstr(g_lv_prev, "~n~")) { g_lv_req = 1; g_lv_req_t = now_ms(); }   /* both carry a song */
    snprintf(g_lv_prev, sizeof g_lv_prev, "%s", t);
}
/* Station bitmap (own block RI_BM, ri.c v2): every station sound id marked here gets our music in the inject cave, besides
   RS.target. Used by the live label hop (the neighbour plays our song during the hop = no blip of its own music) and by
   the folder stations. A local copy; written whole when it changes and checked again every second (the own block is
   new at every game start). */
#define RI_BM 0xE802C00u
static uint8_t g_rbm[128]; static int g_rbm_dirty = 1; static int64_t g_rbm_chk;
static void rbm_set(uint32_t id, int on) {
    if (id >= 1024) return;
    uint8_t b = g_rbm[id >> 3], m = (uint8_t)(1u << (id & 7)), nb = on ? (uint8_t)(b | m) : (uint8_t)(b & ~m);
    if (nb != b) { g_rbm[id >> 3] = nb; g_rbm_dirty = 1; }
}
static void rbm_sync(void) {
    int64_t now = now_ms();
    if (!g_rbm_dirty && now - g_rbm_chk < 1000) return;
    g_rbm_chk = now;
    uint8_t cur[128];
    if (!g_rbm_dirty && !phys_rw(g_base + RI_BM, cur, sizeof cur, 0) && !memcmp(cur, g_rbm, sizeof cur)) return;
    if (!phys_rw(g_base + RI_BM, g_rbm, sizeof g_rbm, 1)) g_rbm_dirty = 0;
}
static uint32_t g_lv_mute = 0xFFFF; static int64_t g_lv_mute_end; static int g_lv_blankhop;   /* the hop station's sound id while it plays our song */
static void lv_mute(uint64_t st) {
    uint16_t id = 0xFFFF;
    if (g_lv_mute != 0xFFFF) { rbm_set(g_lv_mute, 0); g_lv_mute = 0xFFFF; }
    if (st && !rc_rd(st + 8, &id, 2) && id != 0xFFFF && id != (uint16_t)g_ri_target) { g_lv_mute = id; rbm_set(id, 1); }
    if (g_ri_blank == 1 && st && !phys_rw(g_base + RI_BLANK_HOP, &st, 8, 1)) g_lv_blankhop = 1;   /* no song line for it while the hop runs */
    g_lv_mute_end = 0;
    rbm_sync();
    lg("Radio live label: hop station sound id %u plays our song", g_lv_mute);
}
static void lv_unmute_tick(void) {      /* 1.5 s after the hop ended; at once when the player is on that station by choice */
    if (g_lv_mute == 0xFFFF) {
        if (g_lv_blankhop) { uint64_t z = 0; if (!phys_rw(g_base + RI_BLANK_HOP, &z, 8, 1)) g_lv_blankhop = 0; }
        return;
    }
    int64_t now = now_ms();
    if (!g_lv_mute_end) g_lv_mute_end = now + 1500;
    uint64_t ro = 0, c = 0; uint16_t id = 0xFFFF;
    if (!rc_rd(g_base + 0xDCEC6C0u, &ro, 8) && ro && !rc_rd(ro + 0xF68, &c, 8) && c && !rc_rd(c + 8, &id, 2) && id == g_lv_mute) g_lv_mute_end = now;
    if (now < g_lv_mute_end) return;
    rbm_set(g_lv_mute, 0); g_lv_mute = 0xFFFF; rbm_sync();
    if (g_lv_blankhop) { uint64_t z = 0; if (!phys_rw(g_base + RI_BLANK_HOP, &z, 8, 1)) g_lv_blankhop = 0; }   /* its song line back */
    lg("Radio live label: hop station back to its own music");
}
/* Live label (RADIO-INJECT.md sec. 8). Method from lowbit's viradio (PR #122, label.c label_refresh, reused with the
   user's permission): the wheel builds a station's label only on a selection change, which it queues as a script event
   for listener 0x2C790E9C in the queued-script-event manager [RVA 0xE7688E0] (+0x10 lock, +0x30 bucket count low 28 bits,
   +0x38 buckets of 0x210 B: 16 control bytes + 16 entries {u64 key, u32 cap, u32 count, u32 head, u32 pad, u64 ring of
   24-B events}; dispatcher 0x524FD30 pops ring[head], head = (head + 1) % cap, count-- under the lock [seen]). Event
   {u32 0x984750E7, u32 index in radio +0x40, u64 list 0x0D2342B225F3C684, u32 0, u32 7}. The script ignores a selection
   of the index it already has, so: select the neighbour, then Custom again (~0.25 s; the neighbour is heard that long).
   Safer than the PR (lowbit's note: a player move during the hop could leave the wheel one selection behind):
   - starts only with the wheel open on Custom for 400 ms, the queue empty with its head unchanged for 400 ms (no wheel
     move), the pad held word unchanged 300 ms, L2 / R2 released, right stick centred (pad +0x40 / +0x44), and the
     wheel's OWN last event (ring[head - 1]) = radio list + Custom's index (= the highlight is on Custom);
   - each write: queue re-read (count 0, same head / cap / ring), slot written, re-read (still count 0) before count = 1,
     then our event checked in its slot; any difference = the wheel pushed: our event is not used / theirs stands;
   - Custom goes back in only when no event of the wheel's own came; a foreign event = the player moved: their choice
     stands (the script follows it; our second event never comes after it). Neighbour event not served in 2 s = taken
     back out of the queue (count 0 again), never left to fire later;
   - verify: radio on the station of the wheel's last own event (W)? If not, ONE heal event for W, checked; still wrong =
     off for this game;
   - at most one hop per label text, 0.7 s apart; 2 failures = off for this game. Any read failing = nothing written.
   v2: the hop station plays OUR song while the hop runs (station bitmap, ri.c v2) and shows no song line (blank2.asm), so
   nothing of that station is heard or seen. Both events go in one write. On by default; radio.txt live_label=0 = off. */
#define LV_EVENTS 0xE7688E0u
#define LV_LISTEN 0x2C790E9Cull
#define LV_SELECT 0x984750E7u
#define LV_LIST   0x25F3C684u                    /* low half of the event's list value; the high half changes per launch (console 2026-12-03: 0x282C0DFC / lowbit 0x0D2342B2) */
#define LV_PAD_RX 0xE063670u                      /* pad 0 +0x40 RX, +0x44 RY floats (GYRO-SYSTEM.md; right stick verified) */
/* queue slot [seen, runs\lvbug\LVBUG.md]: +0 u32 key (+4 junk), +8 cap, +0xC count, +0x10 head (pop), +0x14 TAIL (push:
   the game's push 0x2FAE110 writes ring[tail], tail = (tail + 1) % cap, count + 1). Healthy: (head + count) % cap == tail.
   Before 2026-12-04 our push never moved tail (lowbit's PR the same): head ran ahead of tail for the rest of the game and
   the wheel popped old events = wrong station names (console: head 0 tail 4 count 0; head = tail fixed the names live). */
typedef struct { uint64_t key; uint32_t cap, count, head, tail; uint64_t ring; } lv_q;
typedef struct { uint32_t id, index; uint64_t list; uint32_t zero, arg; } lv_ev;
static int g_lv_cfg = -1, g_lv_off;              /* radio.txt live_label (read once per game); 1 = off for this game */
static struct {
    int stage, fails, heal; int64_t t, open_t, pad_t, q_t, last_hop;
    uint32_t pad_last, q_head, q_cap, head0, idx, other;
    uint64_t entry, ring, neighbour, list; char done_for[RI_LBL_N];   /* list = the wheel's own value, copied */
} g_lv;
static void lv_reset(void) { memset(&g_lv, 0, sizeof g_lv); g_lv_cfg = -1; g_lv_off = 0; g_lv_req = 0; g_lv_prev[0] = 0; }
static int lv_cfg(void) {
    if (g_lv_cfg >= 0) return g_lv_cfg;
    /* default 2 (console 2026-12-04: the same-station refresh is smooth, ~65 ms, names stay right with the tail fix);
       radio.txt live_label=0 off, 1 = the old neighbour hop */
    FILE *f = fopen(RADIO_DIR "/radio.txt", "r"); char l[128];
    g_lv_cfg = 2;
    /* 1 = hop via the neighbour station; 2 = one "focus Custom" event for Custom itself (no hop, no flicker; test
       2026-12-04: the game's own list code re-sends focus for the current index to refresh, LVBUG.md) */
    if (f) { while (fgets(l, sizeof l, f)) if (!strncmp(l, "live_label=", 11)) { int v = atoi(l + 11); g_lv_cfg = v == 1 || v == 2 ? v : 0; } fclose(f); }
    lg("Radio live label: %s (radio.txt live_label=%d)", g_lv_cfg == 2 ? "on, same-station refresh" : g_lv_cfg ? "on, hop" : "off", g_lv_cfg);
    return g_lv_cfg;
}
/* the label listener's queue entry; 0 = not found / not sane */
static uint64_t lv_queue(lv_q *q) {
    uint64_t mgr = 0, tab = 0; uint32_t n = 0;
    if (rc_rd(g_base + LV_EVENTS, &mgr, 8) || !mgr || rc_rd(mgr + 0x38, &tab, 8) || !tab || rc_rd(mgr + 0x30, &n, 4)) return 0;
    n &= 0xFFFFFFF;
    for (uint32_t b = 0; b < n && b < 64; b++) {
        uint8_t bk[0x210];
        if (rc_rd(tab + b * 0x210ull, bk, sizeof bk)) return 0;
        for (int s = 0; s < 16; s++) {
            memcpy(q, bk + 0x10 + s * 0x20, sizeof *q);
            /* console 2026-12-04: only the low 32 bits are the key; the high half held 0x10 this game (0x102c790e9c) */
            if (bk[s] < 0x80 && (uint32_t)q->key == (uint32_t)LV_LISTEN)
                return q->cap && q->cap <= 64 && q->ring && q->head < q->cap && q->count <= q->cap ? tab + b * 0x210ull + 0x10 + s * 0x20ull : 0;
        }
    }
    return 0;
}
/* the wheel's station list; Custom's index or -1 */
static int lv_stations(uint64_t *st, uint32_t *wheel) {
    uint64_t ro = 0; *wheel = 0;
    if (rc_rd(g_base + 0xDCEC6C0u, &ro, 8) || !ro || rc_rd(ro + 0x964, wheel, 4) || *wheel < 2 || *wheel > 64 ||
        rc_rd(ro + 0x40, st, *wheel * 8ull)) { *wheel = 0; return -1; }
    for (uint32_t i = 0; i < *wheel; i++) if (st[i] == g_ri_st) return (int)i;
    return -1;
}
/* #139 (lowbit, PR #174): Custom highlighted in the radio wheel, from the wheel's own events in its queue. Opening the
   wheel queues {tab, entry}, a tab change {tab, entry}, L1 / R1 {entry}: LV_SELECT events with list low half 0x77D5B725
   (tab) or LV_LIST (entry; on the RADIO tab its index in the station list +0x40). The ring keeps only the last cap events,
   and other events (X = radio on / off, the weapon wheel) push ours out, so every poll applies the whole ring oldest to
   newest on top of the last result: a tab event clears the entry, an entry event sets it. Cleared while the wheel is
   closed. */
#define RW_TAB 0x77D5B725u
static int wheel_custom_entry(void) {
    lv_q q; lv_ev ev[64]; uint64_t st[64]; uint32_t wheel = 0;
    if (lv_queue(&q) && !rc_rd(q.ring, ev, q.cap * sizeof ev[0]))
        for (uint32_t k = 0; k < q.cap; k++) {
            const lv_ev *e = &ev[(q.head + q.count + k) % q.cap];
            if (e->id != LV_SELECT) continue;
            if ((uint32_t)e->list == RW_TAB) g_rw_entry = -1;
            else if ((uint32_t)e->list == LV_LIST) g_rw_entry = (int)e->index;
        }
    int idx = lv_stations(st, &wheel);
    return idx >= 0 && g_rw_entry == idx;
}
/* newest station selection in the ring (an X press queues 0xB841988C after it: lowbit, PR #175); 0 = found */
static int lv_last_sel(const lv_q *q, lv_ev *out) {
    for (uint32_t k = 1; k <= q->cap; k++) {
        lv_ev e; if (rc_rd(q->ring + (uint64_t)((q->tail + q->cap - k) % q->cap) * sizeof e, &e, sizeof e)) return -1;
        if (e.id == LV_SELECT && (uint32_t)e.list == LV_LIST) { *out = e; return 0; }
    }
    return -1;
}
static uint64_t lv_cur(void) { uint64_t ro = 0, c = 0; if (rc_rd(g_base + 0xDCEC6C0u, &ro, 8) || !ro || rc_rd(ro + 0xF68, &c, 8)) return 0; return c; }
/* one event into the EMPTY queue at head: 0 = ours is in (pending or taken), -1 = nothing done, -2 = the wheel pushed too */
static int lv_put(uint32_t index, uint32_t head, uint32_t cap) {
    lv_q q; uint64_t e = lv_queue(&q);
    if (!e || e != g_lv.entry || q.count || q.head != head || q.tail != head || q.cap != cap || q.ring != g_lv.ring) return -1;
    lv_ev ev = { LV_SELECT, index, g_lv.list, 0, 7 }, chk; uint32_t one = 1, nt = (head + 1) % cap;
    uint64_t slot = q.ring + (uint64_t)head * sizeof ev;              /* = ring[tail] (healthy, empty queue) */
    if (rc_wr(slot, &ev, sizeof ev)) return -1;                   /* slot first: the dispatcher reads it only once count = 1 */
    if (lv_queue(&q) != e || q.count || q.head != head || q.tail != head) return -1;   /* the wheel pushed meanwhile */
    if (rc_wr(e + 0x14, &nt, 4) == -1) return -1;                 /* tail + 1, like the game's push */
    if (rc_wr(e + 12, &one, 4) == -1) return -1;                  /* -2 = read back differs (taken already): checked below */
    if (lv_queue(&q) != e || rc_rd(slot, &chk, sizeof chk) || memcmp(&chk, &ev, sizeof ev)) return -2;
    if (!((q.count == 1 && q.head == head) || (!q.count && q.head == (head + 1) % cap))) return -2;
    return 0;
}
/* our pending event out again (count 1 -> 0) while it is still the only one, unserved; 0 = taken out */
static int lv_retract(uint32_t head) {
    lv_q q; lv_ev chk; uint32_t zero = 0;
    if (lv_queue(&q) != g_lv.entry || q.count != 1 || q.head != head ||
        rc_rd(q.ring + (uint64_t)head * sizeof chk, &chk, sizeof chk) || chk.id != LV_SELECT || chk.index != g_lv.other) return -1;
    kernel_proc_copyin(g_pid, &zero, (intptr_t)(g_lv.entry + 12), 4);
    kernel_proc_copyin(g_pid, &head, (intptr_t)(g_lv.entry + 0x14), 4);   /* tail back too */
    return lv_queue(&q) == g_lv.entry && !q.count && q.head == head && q.tail == head ? 0 : -1;
}
static int lv_input_idle(int64_t now) {
    uint32_t h = 0; float rs[2] = {0};
    if (rc_rd(g_base + PAD0_HELD, &h, 4) || rc_rd(g_base + LV_PAD_RX, rs, 8)) { g_lv.pad_t = now; return 0; }
    (void)rs;   /* v3b: the stick may stay pushed toward Custom (the wheel's own selection; a move of the highlight is
                   caught by the queue / last-event checks); only buttons count, L2 / R2 must be up */
    if (h != g_lv.pad_last || (h & 3)) { g_lv.pad_last = h; g_lv.pad_t = now; }
    return now - g_lv.pad_t >= 150;                 /* v4: no button change for 0.15 s */
}
static void lv_fail(const char *why) {
    lg("Radio live label: %s", why);
    g_lv.stage = 0;
    if (++g_lv.fails >= 2 && !g_lv_off) { g_lv_off = 1; lg("Radio live label: off for this game (2 failures)"); }
}
static void lv_to_verify(int64_t now, const char *why) { if (why) lg("Radio live label: %s", why); g_lv.stage = 3; g_lv.t = now; }
/* every 50 ms (game loop), Custom by radio inject only */
static void lv_tick(void) {
    if (!g_game || g_rc_state != 2 || g_ri != 1 || !g_ri_st) { g_lv_req = 0; g_lv.stage = 0; return; }
    rbm_sync();
    if (!g_lv.stage) lv_unmute_tick();
    if (g_lv_off || !lv_cfg()) { g_lv_req = 0; g_lv.stage = 0; return; }
    int64_t now = now_ms();
    int open = wheel_on_custom(), idle = lv_input_idle(now);
    if (!open) g_lv.open_t = now;
    lv_q q; uint64_t e = lv_queue(&q);
    {   /* guard (2026-12-04): empty queue with head != tail = broken by an old push (ours before this fix, or an earlier
           payload in this game): head = tail, only when the same values were seen on the previous tick too (50 ms) */
        static uint64_t ge; static uint32_t gh, gt; static int gseen;
        if (e && !q.count && q.cap && q.cap <= 64 && q.head != q.tail && q.tail < q.cap) {
            if (gseen && ge == e && gh == q.head && gt == q.tail) {
                uint32_t t = q.tail; int r = kernel_proc_copyin(g_pid, &t, (intptr_t)(e + 0x10), 4);
                lg("Radio live label: wheel queue repaired (head %u -> tail %u) rc %d", q.head, q.tail, r);
                gseen = 0; e = lv_queue(&q);
            } else { gseen = 1; ge = e; gh = q.head; gt = q.tail; }
        } else gseen = 0;
    }
    if (!e || q.count || q.head != g_lv.q_head || q.cap != g_lv.q_cap) { g_lv.q_t = now; if (e) { g_lv.q_head = q.head; g_lv.q_cap = q.cap; } }
    uint64_t st[64]; uint32_t wheel = 0; lv_ev last;
    if (g_lv.stage == 0) {
        if (!g_lv_req) return;
        if (now - g_lv_req_t > 5000 || (!open && now - g_lv_req_t > 600)) { g_lv_req = 0; return; }   /* not shown now: built fresh on the next view */
        if (!open || now - g_lv.open_t < 150 || !idle || !e || now - g_lv.q_t < 150 || now - g_lv.last_hop < 600) {   /* v4: 0.15 s / 0.15 s / 0.6 s (tail fixed) */
            static int64_t why_for;                   /* once per request, after 1.5 s: which rule holds the hop back */
            if (now - g_lv_req_t > 1500 && why_for != g_lv_req_t) {
                why_for = g_lv_req_t;
                lg("Radio live label: waiting: wheel on Custom %d (%lld ms), buttons quiet %d, queue %d (quiet %lld ms: count %u head %u cap %u), since last hop %lld ms",
                   open, (long long)(now - g_lv.open_t), idle, e != 0, (long long)(now - g_lv.q_t), q.count, q.head, q.cap, (long long)(now - g_lv.last_hop));
            }
            return;
        }
        if (!strcmp(g_lbl_last, g_lv.done_for)) { g_lv_req = 0; return; }
        int idx = lv_stations(st, &wheel);
        if (idx < 0 || lv_last_sel(&q, &last)) { g_lv_req = 0; return; }
        if (last.id != LV_SELECT || (uint32_t)last.list != LV_LIST || last.index != (uint32_t)idx) {
            lg("Radio live label: wheel's last event %08x idx %u list %016llx is not Custom (%d): no hop",
               last.id, last.index, (unsigned long long)last.list, idx);
            g_lv_req = 0; return;
        }
        uint32_t other = lv_cfg() == 2 ? (uint32_t)idx : (uint32_t)idx + 1 < wheel ? (uint32_t)idx + 1 : (uint32_t)idx - 1;
        g_lv_req = 0;
        if (!st[other]) return;
        g_lv.list = last.list; g_lv.entry = e; g_lv.ring = q.ring; g_lv.head0 = q.head; g_lv.idx = (uint32_t)idx; g_lv.other = other; g_lv.neighbour = st[other];
        g_lv.heal = 0; g_lv.last_hop = now; snprintf(g_lv.done_for, sizeof g_lv.done_for, "%s", g_lbl_last);
        if (other != (uint32_t)idx) lv_mute(st[other]);   /* before the event: the neighbour never plays its own song */
        int r = lv_put(other, q.head, q.cap);      /* v3: one event at a time again, like the PR (the one-write v2 is
                                                      suspected in the mixed names/icons, console 2026-12-03) */
        if (r == -1) { lg("Radio live label: queue changed before the write: no hop"); g_lv_mute_end = now; return; }
        if (r == -2) { lv_to_verify(now, "the wheel pushed during the write: checking it"); return; }
        g_lv.stage = other == (uint32_t)idx ? 4 : 1; g_lv.t = now;
        if (g_lv.stage == 4) lg("Radio live label: focus event for Custom %u (no hop)", (unsigned)idx);
        else lg("Radio live label: hop to station %u (Custom %u)", other, (unsigned)idx);
        return;
    }
    if (!e || e != g_lv.entry || q.ring != g_lv.ring || q.cap != g_lv.q_cap) { lv_fail("queue moved during the hop: stopped"); return; }
    uint32_t cap = q.cap, h1 = (g_lv.head0 + 1) % cap, h2 = (g_lv.head0 + 2) % cap;
    uint64_t cur = lv_cur();
    if (g_lv.stage == 4) {                        /* mode 2: our one event for Custom pending or taken */
        int pend = q.count == 1 && q.head == g_lv.head0, taken = !q.count && q.head == h1;
        if (taken) { lg("Radio live label: focus event served (%lld ms)", (long long)(now - g_lv.t)); g_lv.stage = 0; g_lv.fails = 0; return; }
        if (!pend) { lv_to_verify(now, "the player moved the wheel: their choice stands"); return; }
        if (now - g_lv.t > 2000) { if (!lv_retract(g_lv.head0)) lv_fail("focus event not served in 2 s: taken back out"); else lv_to_verify(now, "focus event not served in 2 s"); }
        return;
    }
    if (g_lv.stage == 1) {                        /* ours (the neighbour) pending or taken, nothing else may have come */
        int pend = q.count == 1 && q.head == g_lv.head0, taken = !q.count && q.head == h1;
        if (!pend && !taken) { lv_to_verify(now, "the player moved the wheel during the hop: their choice stands"); return; }
        if (pend) {
            if (now - g_lv.t <= 2000) return;
            if (!lv_retract(g_lv.head0)) lv_fail("the neighbour's event was not served in 2 s: taken back out");
            else lv_to_verify(now, "the neighbour's event was not served in 2 s and could not be taken back");
            return;
        }
        if (cur != g_lv.neighbour && now - g_lv.t < 1000) return;      /* wait for the retune (or 1 s) */
        if (!idle && now - g_lv.t < 2000) return;                       /* a quiet moment for the second event */
        if (lv_put(g_lv.idx, h1, cap)) { lv_to_verify(now, "the wheel moved before Custom went back: their choice stands"); return; }
        g_lv.stage = 2; g_lv.t = now;
        return;
    }
    if (g_lv.stage == 2) {                        /* ours (Custom) pending or taken */
        int pend = (q.count == 2 && q.head == g_lv.head0) || (q.count == 1 && q.head == h1), taken = !q.count && q.head == h2;
        if (!pend && !taken) { lv_to_verify(now, NULL); return; }       /* a wheel event after ours: checked */
        if (pend) { if (now - g_lv.t > 2000) lv_to_verify(now, "Custom's event not served in 2 s (it stays, it selects Custom)"); return; }
        if (cur == g_ri_st) { lg("Radio live label: label rebuilt (hop via %u, %lld ms)", g_lv.other, (long long)(now - g_lv.last_hop)); g_lv.stage = 0; g_lv.fails = 0; return; }
        if (now - g_lv.t >= 1000) lv_to_verify(now, NULL);
        return;
    }
    /* stage 3, verify: the wheel's highlight = its last event W (ring[head - 1]); the radio must be on station W */
    if (q.count) { if (now - g_lv.t > 3000) lv_fail("verify: the queue stays busy"); return; }
    if (now - g_lv.t < 300) return;
    lv_stations(st, &wheel);
    if (!wheel || lv_last_sel(&q, &last)) { lv_fail("verify: no radio selection in the queue"); return; }
    if (last.id != LV_SELECT || last.list != g_lv.list || last.index >= wheel) { lv_fail("verify: last event is not a radio selection (no heal)"); return; }
    if (cur == st[last.index]) { lg("Radio live label: verified, radio on the wheel's selection %u", last.index); g_lv.stage = 0; return; }
    if (now - g_lv.t < 1000) return;              /* a retune can take a moment */
    if (g_lv.heal) {
        g_lv_off = 1; g_lv.stage = 0;
        lg("Radio live label: radio %llx is not on the wheel's selection %u after a heal: off for this game", (unsigned long long)cur, last.index);
        return;
    }
    if (!idle) { if (now - g_lv.t > 4000) lv_fail("verify: no quiet moment for the heal"); return; }
    g_lv.heal = 1; g_lv.t = now;
    if (lv_put(last.index, q.head, cap)) { lv_fail("heal: queue changed"); return; }
    lg("Radio live label: heal: event for the wheel's selection %u (radio was %llx)", last.index, (unsigned long long)cur);
}
/* Own wheel icon (RADIO-INJECT.md sec. 7; game facts from the user's notes + our dump decode, our own code). Custom's row
   uses the donor station's icon key (The Vault). That row's texture is swapped for ours; anything failing = The Vault stays.
   1. ri_iconhook (runs/radioinject/icon.c, 312 B at RI_ICONHOOK) is chained in front of the names cave at the text
      lookup 0x1F6B340 (a game UI thread). Pass 1: the UI image factory 0x8EE1900(1, 1, &{128, 128}, 0, 0, 0)
      (= RawImage::Create, format 1 RGBA) -> image, count +1. It never makes a GPU texture (+0x10 stays 0, any thread).
   2. image +0x38 -> plane {u32 w, u32 h, u64 pitch, u64 size, u8 *data}: 128 rows of 512 B from RI_ICON_RGBA (ri_icon.h,
      made from one .rgba file by the Makefile; /data/vi-patch/radio/icon-bgra.txt swaps R and B for a test).
   3. Pass 2: the hook starts one helper thread (libkernel pthread_create) that calls GetTexture 0x8EF1290(image, tm)
      (image vtable slot 22) with tm = [[0xAF8D9F0] + 0x9E80] (UI HAL's texture manager, vtable 0xA3E59A8; the other HAL
      0xAF8D9F8 as fallback). Off the render thread that call queues the texture and waits until the render thread made it,
      so only our helper waits. Result: [image+0x10] = texture (vtable 0xA3E5C50), [[tex+0x60]] = grcTexture (128x128).
   4. Row of an icon key (game 0x2917FA0, read here without calling it): bucket [0xE379C10 + (key & 0xFFF) * 8], count
      u16 [0xE377C00 + (key & 0xFFF) * 2], u64 entries whose low 41 bits == key >> 23; object = [[0xE376C00 + page * 8]] +
      off (page = bits 41..48, off = (bits 49..63) * 8). Slot = [0xE76F230] + (u16 [object + 6] << 4): +0 texture,
      bytes +0xC / +0xE both non-zero = in use. The row exists only after the wheel drew it once.
   5. Never ours in the slot when the game drops it (ic_follow, every 50 ms): dropping it (loading a save) frees
      [object + 0x18] through the streaming allocator, and ours is not from that pool -> int 0x41 / SIGBUS (issue #135).
      Ours while playing; the game's own texture (g_ic_orig) back as soon as the game pauses (a save is loaded from the
      pause menu) or the slot stops being in use. Only while the wheel is open was too late: the wheel takes its icon
      when it opens, so a 50 ms poll gave ours on some opens and The Vault's on others. */
#include "ri_icon.h"
#include "ri_iconhook.h"
#define RI_ICONHOOK 0x8F6AE70u     /* stays in the eboot cave: moved to the own block, the game closed when the wheel was scrolled (console 2026-12-02); it starts a game thread (icon_worker) */
#define RI_IC       0xE7C6E50u                 /* {u32 req, u32 done, u64 img, u64 tm, u64 pthread_create, u64 tex} 0x28 B */
#define RI_HAL_A    0xAF8D9F0u                 /* bss pointers to the two UI HALs; HAL +0x9E80 = texture manager */
#define RI_HAL_B    0xAF8D9F8u
#define RI_TM_VT    0xA3E59A8u                 /* texture manager vtable (RVA) */
#define RI_TEX_VT   0xA3E5C50u                 /* UI texture vtable (RVA; VA 0xA7E5C50) */
static int g_ic;                              /* 0 not yet, 1 waiting for the image, 3 waiting for its texture, 2 ready, -1 off */
static int64_t g_ic_t;
static uint64_t g_ic_tex, g_ic_orig, g_ic_slot, g_ic_img;
static int g_ic_wait_log;
static const uint8_t IC_NAMES_JMP[8] = { 0xe9, 0x3b, 0x05, 0x00, 0x07, 0x90, 0x90, 0x90 };
static int tex_dims_ok(uint64_t t, int want128) {
    uint16_t wh[2] = {0};
    if (t < 0x100000000ull || (t & 7) || rc_rd(t + 0x38, wh, 4)) return 0;
    return want128 ? wh[0] == 0x80 && wh[1] == 0x80 : wh[0] >= 1 && wh[0] <= 4096 && wh[1] >= 1 && wh[1] <= 4096;
}
static void ic_site_back(void) {             /* text lookup site back to the names jump (only if it is ours) */
    uint8_t site[8]; int32_t rel = (int32_t)(RI_ICONHOOK - (CAP_SITE + 5));
    if (!phys_rw(g_base + CAP_SITE, site, 8, 0) && site[0] == 0xe9 && !memcmp(site + 1, &rel, 4)) phys_rw(g_base + CAP_SITE, (void *)IC_NAMES_JMP, 8, 1);
}
static int ic_site_hook(void) {
    uint8_t site[8]; int32_t rel = (int32_t)(RI_ICONHOOK - (CAP_SITE + 5));
    uint8_t hj[8] = { 0xe9, 0, 0, 0, 0, 0x90, 0x90, 0x90 }; memcpy(hj + 1, &rel, 4);
    if (phys_rw(g_base + CAP_SITE, site, 8, 0) || memcmp(site, IC_NAMES_JMP, 8)) { lg("Radio icon: text lookup site is not the payload names jump: The Vault icon stays"); return -1; }
    return phys_rw(g_base + CAP_SITE, hj, 8, 1);
}
static uint64_t ic_tm(void) {                 /* the UI texture manager (checked by its vtable) */
    static const uint32_t hals[2] = { RI_HAL_A, RI_HAL_B };
    for (int i = 0; i < 2; i++) {
        uint64_t hal = 0, tm = 0, vt = 0, rt = 0;
        if (phys_rw(g_base + hals[i], &hal, 8, 0) || !hal || rc_rd(hal + 0x9E80, &tm, 8) || !tm || rc_rd(tm, &vt, 8)) continue;
        rc_rd(tm + 0x48, &rt, 8);
        lg("Radio icon: HAL %c %llx texture manager %llx vt %llx render thread %llx", 'A' + i, (unsigned long long)hal,
           (unsigned long long)tm, (unsigned long long)(vt - g_base), (unsigned long long)rt);
        if (vt == g_base + RI_TM_VT) return tm;
    }
    return 0;
}
static uint64_t ic_pthread_create(void) {
    static const char *const libs[] = { "libkernel.sprx", "libkernel_web.sprx", "libkernel_sys.sprx" };
    uint32_t h = 0; intptr_t f = 0;
    for (int i = 0; i < 3 && !f; i++) if (!kernel_dynlib_handle(g_pid, libs[i], &h) && h) f = kernel_dynlib_dlsym(g_pid, h, "pthread_create");
    return (uint64_t)f;
}
/* validator: image +0x10 == tex, tex vtable 0xA3E5C50, [[tex+0x60]] = grcTexture 128x128 */
static uint64_t ic_check_tex(uint64_t img, uint64_t tex) {
    uint64_t link = 0, vt = 0, p60 = 0, g = 0;
    if (!tex || rc_rd(img + 0x10, &link, 8) || link != tex || rc_rd(tex, &vt, 8) || vt != g_base + RI_TEX_VT ||
        rc_rd(tex + 0x60, &p60, 8) || !p60 || rc_rd(p60, &g, 8) || !tex_dims_ok(g, 1)) {
        lg("Radio icon: texture check failed (image %llx link %llx tex %llx vt %llx grc %llx): The Vault icon stays",
           (unsigned long long)img, (unsigned long long)link, (unsigned long long)tex, (unsigned long long)(vt ? vt - g_base : 0),
           (unsigned long long)g);
        return 0;
    }
    return g;
}
#define RI_OWN_ICON 1   /* own VI icon ON again, through the image hook (ip_tick, runs/iconfix/ICONFIX.md): the slot swap
                           (ic_follow) crashed when the game unloaded the wheel icons while playing (console 2026-12-03) */
/* Folders in Custom (issues #131 / #149, design B): the player writes /data/vi-patch/radio/folders.txt (N, then
   k|songs|cover 0/1|name per folder) and covers/<k>.rgba (128x128 RGBA). The steps below make ONE texture per folder
   (its cover, else the VI icon), all ours and all pinned; the image hook hands the wheel the current folder's one.
   L3 with the wheel open on Custom = next folder (rc_pad). Nothing of ours goes into
   game-owned memory: the folder switch only changes OUR pointer IP_OURS. */
static void fic_load(void) {                 /* folders.txt -> count, songs, cover flags; current = first with songs */
    FILE *f = fopen(RADIO_DIR "/folders.txt", "r"); char l[160]; int n = 0;
    g_fic_n = 1; g_fic_songs[0] = 1; g_fic_cover[0] = 0;
    if (f) {
        if (fgets(l, sizeof l, f)) n = atoi(l);
        if (n < 1) n = 1; if (n > FIC_MAX) n = FIC_MAX;
        for (int k = 0; k < n; k++) { g_fic_songs[k] = 0; g_fic_cover[k] = 0; }
        while (fgets(l, sizeof l, f)) {
            int k = -1, s = 0, c = 0;
            if (sscanf(l, "%d|%d|%d|", &k, &s, &c) == 3 && k >= 0 && k < n) {
                g_fic_songs[k] = s; g_fic_cover[k] = c;
                char *nm = strchr(l, '|'); if (nm) nm = strchr(nm + 1, '|'); if (nm) nm = strchr(nm + 1, '|');
                snprintf(g_fic_name[k], sizeof g_fic_name[k], "%s", nm ? nm + 1 : "");
                g_fic_name[k][strcspn(g_fic_name[k], "\r\n")] = 0;
            }
        }
        fclose(f);
        g_fic_n = n;
    }
    g_fold = 0; while (g_fold < g_fic_n - 1 && !g_fic_songs[g_fold]) g_fold++;
    /* last-folder.txt = the folder picked last time (by name, so added / removed folders don't shift it) */
    FILE *lf = g_fic_n > 1 ? fopen(RADIO_DIR "/last-folder.txt", "r") : NULL;
    if (lf) {
        char nm[64] = ""; if (fgets(nm, sizeof nm, lf)) nm[strcspn(nm, "\r\n")] = 0; fclose(lf);
        for (int k = 0; nm[0] && k < g_fic_n; k++)
            if (g_fic_songs[k] && !strcmp(nm, g_fic_name[k])) {
                if (k != g_fold) { char c[24]; snprintf(c, sizeof c, "folder %d", k); player_cmd(c); g_fold = k; }
                lg("Radio folders: last folder \"%s\" = folder %d", nm, k); break;
            }
    }
    lg("Radio folders: %d folder(s), playing folder %d", g_fic_n, g_fold);
}
static const uint8_t *fic_pixels(int k) {     /* folder k's cover, else the VI icon */
    static uint8_t px[128 * 128 * 4];
    if (k >= 0 && k < g_fic_n && g_fic_cover[k]) {
        char p[128]; snprintf(p, sizeof p, RADIO_DIR "/covers/%d.rgba", k);
        FILE *f = fopen(p, "rb");
        if (f) { size_t r = fread(px, 1, sizeof px, f); fclose(f); if (r == sizeof px) return px; }
        lg("Radio folders: cover of folder %d unreadable: VI icon", k);
    }
    return RI_ICON_RGBA;
}
static void ri_icon(void) {
    if (!RI_OWN_ICON) return;
    if (g_ic < 0 || !g_ri_iconkey || g_rc_cap == 1) return;   /* the name capture owns the site until it is done */
    if (g_ic == 0 && !g_fic_i) fic_load();
    if (g_ic == 0 && g_fic_i) {               /* next folder's picture: same steps, fresh request block */
        uint64_t ic[5] = { 1, 0, 0, 0, 0 };
        if (phys_rw(g_base + RI_IC, ic, sizeof ic, 1) || ic_site_hook()) { lg("Radio icon: start failed (folder %d)", g_fic_i); ic_site_back(); g_ic = -1; return; }
        g_ic = 1; g_ic_t = now_ms();
        lg("Radio icon: asking the game for folder %d's 128x128 image", g_fic_i);
        return;
    }
    if (g_ic == 0) {
        uint32_t req = 0, done = 0; uint64_t img = 0, tex = 0;
        phys_rw(g_base + RI_IC, &req, 4, 0); phys_rw(g_base + RI_IC + 4, &done, 4, 0);
        phys_rw(g_base + RI_IC + 8, &img, 8, 0); phys_rw(g_base + RI_IC + 0x20, &tex, 8, 0);
        if (img && done == 3) {                       /* texture made by an earlier payload in this game */
            g_ic = -1; g_ic_img = img;
            if (!(g_ic_tex = ic_check_tex(img, tex))) return;
            g_ic = 2; g_ic_wait_log = 0;
            lg("Radio icon: texture %llx from an earlier payload in this game", (unsigned long long)g_ic_tex); return;
        }
        if (img && (done == 2 || req == 3)) { g_ic = 3; g_ic_t = now_ms(); g_ic_img = img; lg("Radio icon: texture still pending from an earlier payload"); return; }
        if (img && done == 1) { g_ic = 1; g_ic_t = now_ms(); lg("Radio icon: image %llx from an earlier payload in this game", (unsigned long long)img); }
        else {
            uint8_t cave[RI_ICONHOOK_LEN], cur[RI_ICONHOOK_LEN];
            g_ic = -1;
            hexb(RI_ICONHOOK_HEX, cave, RI_ICONHOOK_LEN);
            if (phys_rw(g_base + RI_ICONHOOK, cur, sizeof cur, 0)) return;
            if (memcmp(cur, cave, sizeof cave)) {
                for (size_t i = 0; i < sizeof cur; i++) if (cur[i]) { lg("Radio icon: hook area 0x%x not free (older icon hook? restart the game): The Vault icon stays", RI_ICONHOOK); return; }
                if (phys_rw(g_base + RI_ICONHOOK, cave, sizeof cave, 1) || phys_rw(g_base + RI_ICONHOOK, cur, sizeof cur, 0) || memcmp(cur, cave, sizeof cave)) { lg("Radio icon: hook write failed"); return; }
            }
            uint64_t ic[5] = { 1, 0, 0, 0, 0 };            /* req 1, done 0 | img | tm | pthread_create | tex */
            if (phys_rw(g_base + RI_IC, ic, sizeof ic, 1) || ic_site_hook()) { lg("Radio icon: start failed"); ic_site_back(); return; }
            g_ic = 1; g_ic_t = now_ms();
            lg("Radio icon: asking the game for a 128x128 image (site 0x%x -> 0x%x)", CAP_SITE, RI_ICONHOOK);
            return;
        }
    }
    if (g_ic == 1) {
        uint32_t done = 0; uint64_t img = 0;
        phys_rw(g_base + RI_IC + 4, &done, 4, 0);
        if (!done) {
            if (now_ms() - g_ic_t > 10000) { ic_site_back(); g_ic = -1; lg("Radio icon: no text lookup in 10 s: The Vault icon stays"); }
            return;
        }
        ic_site_back();
        g_ic = -1;
        phys_rw(g_base + RI_IC + 8, &img, 8, 0);
        struct { uint32_t w, h; uint64_t pitch, size, data; } d = {0};
        uint64_t dp = 0, link = 0;
        if (!img || rc_rd(img + 0x38, &dp, 8) || !dp || rc_rd(dp, &d, sizeof d)) { lg("Radio icon: factory gave no image (%llx): The Vault icon stays", (unsigned long long)img); return; }
        if (d.w != 0x80 || d.h != 0x80 || d.pitch < 0x200 || d.pitch > 0x2000 || d.size < d.pitch * 128 || !d.data) {
            lg("Radio icon: image %llx is %ux%u pitch %llu size %llu data %llx: not used", (unsigned long long)img, d.w, d.h,
               (unsigned long long)d.pitch, (unsigned long long)d.size, (unsigned long long)d.data); return;
        }
        if (rc_rd(img + 0x10, &link, 8) || link) { lg("Radio icon: image %llx already has a texture %llx: not used", (unsigned long long)img, (unsigned long long)link); return; }
        int bgra = !access(RADIO_DIR "/icon-bgra.txt", F_OK);
        static uint8_t row[512];
        const uint8_t *src = fic_pixels(g_fold);     /* the one picture starts with the current folder's cover */
        g_ip_px = g_fold;
        for (int r = 0; r < 128; r++) {               /* pixels BEFORE the texture is made: the render thread copies them */
            memcpy(row, src + r * 512, 512);
            if (bgra) for (int x = 0; x < 512; x += 4) { uint8_t t = row[x]; row[x] = row[x + 2]; row[x + 2] = t; }
            if (kernel_proc_copyin(g_pid, row, (intptr_t)(d.data + (uint64_t)r * d.pitch), 512)) { lg("Radio icon: pixel write failed at row %d", r); return; }
        }
        lg("Radio icon: our 128x128 picture in image %llx (data %llx pitch %llu%s)", (unsigned long long)img,
           (unsigned long long)d.data, (unsigned long long)d.pitch, bgra ? ", BGRA" : "");
        uint64_t tm = ic_tm(), pc = ic_pthread_create();
        if (!tm || !pc) { lg("Radio icon: texture manager %llx / pthread_create %llx missing: The Vault icon stays", (unsigned long long)tm, (unsigned long long)pc); return; }
        uint64_t zero = 0; uint32_t req = 3;
        if (phys_rw(g_base + RI_IC + 0x10, &tm, 8, 1) || phys_rw(g_base + RI_IC + 0x18, &pc, 8, 1) || phys_rw(g_base + RI_IC + 0x20, &zero, 8, 1) ||
            phys_rw(g_base + RI_IC, &req, 4, 1) || ic_site_hook()) { lg("Radio icon: texture step start failed"); ic_site_back(); return; }
        g_ic = 3; g_ic_t = now_ms(); g_ic_img = img;
        lg("Radio icon: asking the render thread for the texture (helper thread, manager %llx)", (unsigned long long)tm);
        return;
    }
    if (g_ic == 3) {
        uint32_t done = 0; uint64_t tex = 0;
        phys_rw(g_base + RI_IC + 4, &done, 4, 0);
        if (done >= 2) ic_site_back();
        if (done == 4) { g_ic = -1; lg("Radio icon: helper thread did not start: The Vault icon stays"); return; }
        if (done != 3) {
            int64_t el = now_ms() - g_ic_t;
            if (done < 2 && el > 10000) { ic_site_back(); g_ic = -1; lg("Radio icon: no text lookup in 10 s (texture step): The Vault icon stays"); }
            else if (done == 2 && el > 15000) { g_ic = -1; lg("Radio icon: texture not made in 15 s (render thread did not serve it): The Vault icon stays"); }
            return;
        }
        g_ic = -1;
        phys_rw(g_base + RI_IC + 0x20, &tex, 8, 0);
        uint64_t g = ic_check_tex(g_ic_img, tex);
        if (!g) { if (g_fic_i) { g_fic_n = g_fic_i; g_ic = 2; g_ic_tex = g_fic_tex[0]; g_ic_img = g_fic_img[0]; lg("Radio folders: only %d folder picture(s)", g_fic_n); } return; }
        lg("Radio icon: texture %llx made in %lld ms, grcTexture %llx 128x128 (folder %d)", (unsigned long long)tex, (long long)(now_ms() - g_ic_t),
           (unsigned long long)g, g_fic_i);
        if (g_fic_i < FIC_MAX) { g_fic_img[g_fic_i] = g_ic_img; g_fic_tex[g_fic_i] = g; g_fic_ui[g_fic_i] = tex; }
        ++g_fic_i;   /* v3 live icon (console 2026-12-04: pixels written into the shown picture appear at once, wheel open):
                        ONE picture for all folders; a folder switch copies that folder's pixels into it (ip_folder_changed) */
        g_ic_img = g_fic_img[0]; g_ic_tex = g_fic_tex[0];
        g_ic = 2; g_ic_wait_log = 0;
    }
}
/* Own VI icon v3 (runs/iconfix/ICONFIX.md, console 2026-12-03 crash): the old slot swap (ic_follow, removed) put OUR texture into the game's
   streaming icon slot; when the game unloads icons (area streaming, any time) its free 0x2EDA50 -> 0x8480C50 frees the slot
   texture through the streaming pool and ours is not from it -> int 0x41 at 0x8480CA5. v3 never writes the slot: a hook
   in 0x2402ED0 (UI image from icon key; site 0x2402FB0 reads slot +0) hands OUR texture to the image wrap only when the
   key is Custom's (donor key), every other key and every free stays the game's own. Our texture gets one extra ref
   (+0x46) before the hook ever sees it, so no game release can free it. */
/* Own VI icon v3 / iconpick v2 (runs/iconhold/ICONHOLD.md): the hook at 0x2402FB0 hands the wheel OUR picture for
   Custom's icon key, and the cave itself checks before every hand-out that our image still links our UI texture and
   our grcTexture is still pinned (refcount >= 2); otherwise the game's own texture is used. icon.c holds the image
   (+1 at [img+8]); each grcTexture gets +1 at [grc+0x46] before it is published. Nothing of ours is ever put into
   game-owned memory; folders = one fixed entry per folder, switching = one 8-byte store. */
#include "iconpick2.h"                      /* IP2_CAVE_LEN / IP2_CAVE_HEX (runs/iconhold, check_iconpick2.py ALL OK) */
#define IP_CAVE    0xE802D00u
#define IP_KEY     (IP_CAVE + 0x80)         /* u64 Custom's icon key (donor) */
#define IP_CUR     (IP_CAVE + 0x88)         /* u64 address of the entry handed out, 0 = off (game's own texture) */
#define IP_SEEN    (IP_CAVE + 0x90)         /* u32 seen | used | calls | refused (game writes) */
#define IP_LAST    (IP_CAVE + 0xA0)         /* u64 last key (game writes) */
#define IP_PINNED  (IP_CAVE + 0xA8)         /* u64 folder 0 grc after its pin (payload only) */
#define IP_ENT(k)  (IP_CAVE + 0xC0 + (k) * 0x18)   /* {u64 grc, u64 img, u64 uitex}: written once, then read-only */
#define IP_SIZE    0x240
#define IP_SITE    0x2402FB0u
static const uint8_t IP_SITE_ORIG[8] = { 0x48, 0x8b, 0x31, 0x48, 0x85, 0xf6, 0x74, 0x28 };
static const uint8_t IP_SITE_NEW[8]  = { 0xe9, 0x4b, 0xfd, 0x3f, 0x0c, 0x90, 0x90, 0x90 };   /* jmp 0xE802D00; nop x3 */
static int g_ip, g_ip_rebuilds;             /* g_ip: 0 not yet, 1 hooked (cur 0), 2 ours in use, -1 off */

static int ip_install(void) {               /* as the iconfix version, with the v2 cave, 0x240 B checked free */
    uint8_t site[8], cave[IP2_CAVE_LEN], cur[IP_SIZE];
    hexb(IP2_CAVE_HEX, cave, IP2_CAVE_LEN);
    if (!g_own || phys_rw(g_base + IP_SITE, site, 8, 0) || phys_rw(g_base + IP_CAVE, cur, sizeof cur, 0)) return -1;
    if (!memcmp(site, IP_SITE_NEW, 8) && !memcmp(cur, cave, IP2_CAVE_LEN)) return 0;         /* earlier payload */
    if (memcmp(site, IP_SITE_ORIG, 8)) { lg("Radio icon: image site 0x%x is not original: The Vault icon stays", IP_SITE); return -2; }
    for (size_t i = 0; i < sizeof cur; i++) if (cur[i]) { lg("Radio icon: cave 0x%x not free (v1 cave from an older payload? restart the game): The Vault icon stays", IP_CAVE); return -2; }
    uint8_t wh = 0;
    if (rc_rd(g_base + RVA_TIMEFLAGS, &wh, 1) || (wh & 4)) return -1;
    uint64_t key = g_ri_iconkey;
    if (phys_rw(g_base + IP_KEY, &key, 8, 1) || phys_rw(g_base + IP_CAVE, cave, IP2_CAVE_LEN, 1) ||
        phys_rw(g_base + IP_CAVE, cur, IP2_CAVE_LEN, 0) || memcmp(cur, cave, IP2_CAVE_LEN)) { lg("Radio icon: cave write failed"); return -2; }
    if (phys_rw(g_base + IP_SITE, (void *)IP_SITE_NEW, 8, 1) || phys_rw(g_base + IP_SITE, site, 8, 0) || memcmp(site, IP_SITE_NEW, 8)) {
        phys_rw(g_base + IP_SITE, (void *)IP_SITE_ORIG, 8, 1); lg("Radio icon: site write failed"); return -2;
    }
    lg("Radio icon: image hook v2 in (site 0x%x -> 0x%x, key %llx, validator in the cave)", IP_SITE, IP_CAVE, (unsigned long long)g_ri_iconkey);
    return 0;
}
static int ip_alive_k(int k) {
    uint16_t rc = 0; uint64_t g = g_fic_tex[k];
    if (!g || ic_check_tex(g_fic_img[k], g_fic_ui[k]) != g) return 0;   /* ic_check_tex logs a failure */
    return !rc_rd(g + 0x46, &rc, 2) && rc >= 1;
}
static void ip_fill_single(void) {          /* texture from an earlier payload in this game: one folder picture */
    if (g_fic_tex[0] || !g_ic_tex) return;
    uint64_t tex = 0; phys_rw(g_base + RI_IC + 0x20, &tex, 8, 0);
    g_fic_img[0] = g_ic_img; g_fic_tex[0] = g_ic_tex; g_fic_ui[0] = tex;
    if (g_fic_i < 1) g_fic_i = 1;
}
static int ip_npics(void) { return g_fic_i < 1 ? 1 : g_fic_i > FIC_MAX ? FIC_MAX : g_fic_i; }
static void ip_publish(void) {              /* ONE 8-byte store: the cave sees the old entry or the new one, never a mix */
    int k = g_fold < ip_npics() && g_fic_tex[g_fold] ? g_fold : 0;
    uint64_t e = g_base + IP_ENT(k);
    phys_rw(g_base + IP_CUR, &e, 8, 1);
}
/* folder switch: copy the folder's 128x128 RGBA into OUR shown picture's pixel memory. Console 2026-12-04 (peeka /
   pokea): grcTexture +0x18 = pixel memory, linear RGBA, pitch 512, 64 KB, identical to the uploaded rows; a write shows
   at once even with the wheel open. Only our own pinned picture is written (validated first: alive, 128x128). */
static void ip_folder_changed(void) {
    if (g_ip != 2 || !g_fic_tex[0] || !ip_alive_k(0)) return;
    uint64_t g = g_fic_tex[0], mem = 0;
    /* console 2026-12-04: the pixel memory is not always 4 KB aligned (1061e2ac00), so instead of guessing from the
       address, check its CONTENT: first and last row must be exactly the pixels we put in (folder g_ip_px) */
    if (!tex_dims_ok(g, 1) || rc_rd(g + 0x18, &mem, 8) || mem < 0x100000000ull || (mem & 0xFF)) {
        lg("Radio folders: picture memory not found (%llx): icon stays", (unsigned long long)mem); return;
    }
    int bgra = !access(RADIO_DIR "/icon-bgra.txt", F_OK);
    static uint8_t buf[128 * 512], want[512], got[512];
    /* g_ip_px first; then every other folder (console 2026-12-04: after a payload swap mid-game the shown picture still
       holds the folder the EARLIER payload wrote, while this one starts at folder 0) */
    int hit = -1;
    for (int i = -1; i < g_fic_n && hit < 0; i++) {
        int k = i < 0 ? g_ip_px : i;
        if (i >= 0 && k == g_ip_px) continue;
        const uint8_t *old = fic_pixels(k); int ok = 1;
        for (int rr = 0; rr < 128 && ok; rr += 127) {
            memcpy(want, old + rr * 512, 512);
            if (bgra) for (int x = 0; x < 512; x += 4) { uint8_t t = want[x]; want[x] = want[x + 2]; want[x + 2] = t; }
            if (rc_rd(mem + (uint64_t)rr * 512, got, 512) || memcmp(want, got, 512)) ok = 0;
        }
        if (ok) hit = k;
    }
    if (hit < 0) { lg("Radio folders: memory %llx is not one of our pictures: icon stays", (unsigned long long)mem); return; }
    if (hit != g_ip_px) { lg("Radio folders: shown picture is folder %d (an earlier payload's), not %d", hit, g_ip_px); g_ip_px = hit; }
    const uint8_t *px = fic_pixels(g_fold);
    memcpy(buf, px, sizeof buf);
    if (bgra) for (size_t i = 0; i < sizeof buf; i += 4) { uint8_t t = buf[i]; buf[i] = buf[i + 2]; buf[i + 2] = t; }
    int r = kernel_proc_copyin(g_pid, buf, (intptr_t)mem, sizeof buf);
    if (!r) g_ip_px = g_fold;
    lg("Radio folders: folder %d picture written into the shown icon (%llx) rc %d", g_fold, (unsigned long long)mem, r);
}

/* back to "make our pictures again" (after the game's UI dropped them: only seen at the game's core shutdown so far) */
static void ip_rebuild(void) {
    uint64_t zero = 0; phys_rw(g_base + IP_CUR, &zero, 8, 1);   /* cave refuses from now on: The Vault icon */
    if (++g_ip_rebuilds > 2) { g_ip = -1; lg("Radio icon: pictures lost again: The Vault icon for this game"); return; }
    g_ic = 0; g_fic_i = 0; g_ic_tex = 0; g_ic_img = 0; g_ip_pinned = 0;          /* old objects: left as they are (leak) */
    memset(g_fic_tex, 0, sizeof g_fic_tex); memset(g_fic_img, 0, sizeof g_fic_img); memset(g_fic_ui, 0, sizeof g_fic_ui);
    uint64_t z8 = 0; phys_rw(g_base + IP_PINNED, &z8, 8, 1);
    uint64_t zic[5] = {0}; phys_rw(g_base + RI_IC, zic, sizeof zic, 1);   /* else ri_icon would take the OLD image (done 3) */
    g_ip = 1; lg("Radio icon: our pictures were dropped by the game's UI: making them again (%d)", g_ip_rebuilds);
}
static void ip_tick(void) {                 /* every 250 ms (ri_tick) */
    static int64_t t_log;
    if (g_ip < 0 || !g_ri_iconkey) return;
    if (g_ip == 0) { int r = ip_install(); if (r == -2) g_ip = -1; else if (!r) g_ip = 1; return; }
    if (g_ip == 1) {
        if (g_ic != 2 || !g_ic_tex) return;
        ip_fill_single();
        int n = g_ip_pinned;                /* pin +1 at u16 [grc+0x46] BEFORE any game code can see the grc (unchanged) */
        for (; n < ip_npics(); n++, g_ip_pinned = n) {
            uint64_t g = g_fic_tex[n]; uint16_t rc = 0;
            if (!g) continue;
            if (n == 0) { uint64_t p0 = 0; phys_rw(g_base + IP_PINNED, &p0, 8, 0); if (p0 == g) continue; }
            if (rc_rd(g + 0x46, &rc, 2)) return;
            uint16_t rc1 = (uint16_t)(rc + 1);
            if (rc_wr(g + 0x46, &rc1, 2)) { lg("Radio icon: pin failed: The Vault icon stays"); g_ip = -1; return; }
            if (n == 0) phys_rw(g_base + IP_PINNED, &g, 8, 1);
            lg("Radio icon: folder %d texture %llx refcount %u -> %u (pinned)", n, (unsigned long long)g, rc, rc1);
        }
        for (int k = 0; k < ip_npics(); k++) {                       /* entries: written once, before ip_cur points at them */
            if (!g_fic_tex[k]) continue;
            if (!ip_alive_k(k)) { g_ip = -1; return; }
            uint64_t e[3] = { g_fic_tex[k], g_fic_img[k], g_fic_ui[k] };
            if (phys_rw(g_base + IP_ENT(k), e, sizeof e, 1)) return;
        }
        ip_publish(); g_ip = 2;
        lg("Radio icon: %d picture(s) ready, folder %d's given to the image hook (validator in the cave)", ip_npics(), g_fold);
        return;
    }
    uint64_t e = 0;                         /* g_ip == 2: the cave already refuses a dropped picture; we only rebuild */
    if (phys_rw(g_base + IP_CUR, &e, 8, 0) || !e) return;
    int k = (int)((e - g_base - IP_ENT(0)) / 0x18);
    if (k < 0 || k >= FIC_MAX || !ip_alive_k(k)) { ip_rebuild(); return; }
    if (now_ms() - t_log > 30000) {
        uint32_t c[4] = {0}; uint64_t last = 0; uint16_t rc = 0;
        t_log = now_ms(); phys_rw(g_base + IP_SEEN, c, 16, 0); phys_rw(g_base + IP_LAST, &last, 8, 0); rc_rd(g_fic_tex[k] + 0x46, &rc, 2);
        lg("Radio icon: images for Custom %u (ours %u, refused %u), all icon images %u, last key %llx, our refcount %u",
           c[0], c[1], c[3], c[2], (unsigned long long)last, rc);
    }
}
/* every 250 ms while the Custom radio is set up; 1 = inject test active (D3 is not used then) */
static int ri_tick(void) {
    if (!g_ri) ri_install();
    if (g_ri != 1) return 0;
    uint32_t ver = 0;
    if (!phys_rw(g_base + RI_ST + 0x2C, &ver, 4, 0) && ver != RI_MAGIC) { lg("Radio inject: state was cleared: written again"); ri_state_write(); }
    ri_song();
    ri_label();
    ri_icon();
    ip_tick();
    uint16_t id = 0xFFFF;
    if (g_ri_st && !rc_rd(g_ri_st + 8, &id, 2) && id != g_ri_target) {   /* the station's sound id (it can change) */
        g_ri_target = id; phys_rw(g_base + RI_ST + 0x18, &g_ri_target, 4, 1);
        lg("Radio inject: target = Custom (station %llx) sound id %u", (unsigned long long)g_ri_st, id);
    }
    {   static int64_t next;
        if (now_ms() >= next) {
            next = now_ms() + 60000;
            uint32_t c[7] = {0}; uint64_t ring = 0; phys_rw(g_base + RI_ST + 0x30, c, 28, 0); phys_rw(g_base + RI_ST + 8, &ring, 8, 0);
            uint32_t pos[2] = {0}; phys_rw(g_base + RI_ST + 0x10, pos, 8, 0);
            lg("Radio inject: ring %llx w %u r %u target %u calls %u hits %u under %u allocs %u blocks %u", (unsigned long long)ring,
               pos[0], pos[1], g_ri_target, c[0], c[1], c[2], c[3], c[6]);
        }
    }
    return 1;
}
/* D3, every 250 ms (state 2, read only; fields live-confirmed pid 922): radio obj [0xDCEC6C0] +0xF98 = player's vehicle
   (0 on foot), +0xF68 = that radio's station, byte +0x1008 = radio on. Play iff vehicle && station == clone && on. */
static void rc_fast(void) {
    if (!g_game || g_rc_state != 2) return;
    rc_cap_poll();
    if (ri_tick()) {                          /* inject test: the player always runs, the game decides where it is heard */
        if (!g_rc_play) { player_cmd("resume"); g_rc_play = 1; lg("Radio inject: player resume"); }
        return;
    }
    uint64_t obj = 0, veh = 0, cur = 0; uint8_t on = 0;
    rc_rd(g_base + 0xDCEC6C0u, &obj, 8);
    if (obj) { rc_rd(obj + 0xF98, &veh, 8); rc_rd(obj + 0xF68, &cur, 8); rc_rd(obj + 0x1008, &on, 1); }
    int want = obj && veh && cur == g_base + RC_CLONE && on == 1, play = 0;
    static int64_t since;                     /* resume only after the condition held 1.0 s; pause at once */
    if (!want) since = 0; else if (!since) since = now_ms();
    play = want && now_ms() - since >= 1000;
    if (play != g_rc_play) {
        player_cmd(play ? "resume" : "pause");
        lg("Radio: D3 vehicle %llx, station %s, radio %s -> player %s", (unsigned long long)veh,
           cur == g_base + RC_CLONE ? "Custom" : "other", on == 1 ? "on" : "off", play ? "resume" : "pause");
        g_rc_play = play;
    }
}
/* Color filter (PR #105, SoftCastleCode): rows 15 / 16 of the VI-PATCH tab (runs/owntab TOG_ROWS) */
#define CFROW_TITLE_0 OWNTOG_TITLE_15
#define CFROW_VAL_0   OWNTOG_VAL_15
#define CFROW_TITLE_1 OWNTOG_TITLE_16
#define CFROW_VAL_1   OWNTOG_VAL_16
/* Color filter presets: row value = index, 0 = Off. hash = joaat of the game's timecycle modifier name */
/* own presets (CF_VARS, colorfilter.h): {var, value, value B} lists put on the host modifier */
#define CF_NV(a) (uint8_t)(sizeof a / sizeof a[0])
static const struct cf_prm CF_V_MEXICO[] = { {679, 1.0f, 0}, {680, 0.6f, 0}, {681, 0.2f, 0}, {654, 0.8f, 0} };
static const struct cf_prm CF_V_BLEACH[] = { {984, 1.0f, 1.0f}, {1003, 0.4f, 0}, {1007, 1.4f, 0} };
static const struct cf_prm CF_V_COLD[] = { {679, 0.5f, 0}, {680, 0.75f, 0}, {681, 1.0f, 0}, {654, 0.8f, 0} };
static const struct cf_prm CF_V_MATRIX[] = { {679, 0.6f, 0}, {680, 1.0f, 0}, {681, 0.6f, 0}, {984, 1.0f, 1.0f}, {1007, 1.2f, 0} };
static const struct cf_preset CF_PRESETS[] = {
  { "Off", CF_GAME, 0, 0, NULL, 0 },
  { "Vice Neon", CF_GAME, 0x31ff0742u, 10, NULL, 0 },
  { "Miami Pink", CF_GAME, 0x1ed22753u, 8, NULL, 0 },
  { "Mexico Filter", CF_VARS, 0, 10, CF_V_MEXICO, CF_NV(CF_V_MEXICO) },
  { "Golden Hour", CF_GAME, 0xbe2a1262u, 10, NULL, 0 },
  { "Synthwave", CF_GAME, 0x4c573bf2u, 10, NULL, 0 },
  { "Noir", CF_GAME, 0x4d59e4ecu, 10, NULL, 0 },
  { "Old Film", CF_GAME, 0x01057e68u, 10, NULL, 0 },
  { "Night Vision", CF_GAME, 0xcbb5568au, 10, NULL, 0 },
  { "Bleach", CF_VARS, 0, 10, CF_V_BLEACH, CF_NV(CF_V_BLEACH) },
  { "Cold Blue", CF_VARS, 0, 10, CF_V_COLD, CF_NV(CF_V_COLD) },
  { "Matrix", CF_VARS, 0, 10, CF_V_MATRIX, CF_NV(CF_V_MATRIX) },
};
#define CF_N (int)(sizeof CF_PRESETS / sizeof CF_PRESETS[0])
/* ---- Color filter rows (VI-PATCH tab, payload only): one of the game's own timecycle modifiers as a live color look,
   through the per-frame override slot. Steps aside while the game holds the slot (colorfilter.h). */
#define CFCFG DIR_ "/colorfilter.txt"
static struct cf_state g_cf; static struct cf_ui g_cfu; static int32_t g_cf_idx[CF_N];
static int g_cf_ready, g_cf_n_last, g_cf_err, g_cf_tries, g_cf_miss; static int64_t g_cf_try, g_cf_note_at;
static int32_t g_cf_host; static uint64_t g_cf_hobj; static int g_cf_loaded;   /* own presets: host modifier, preset on it */
static int cf_prd(void *c, uint64_t va, void *b, size_t n) { (void)c; return phys_rw(va, b, n, 0); }
static int cf_pwr(void *c, uint64_t va, const void *b, size_t n) { (void)c; return phys_rw(va, (void *)b, n, 1); }
static void cf_reset(void) {
    g_cf = (struct cf_state){ CF_OFF, -1, -1 }; memset(&g_cfu, 0, sizeof g_cfu);
    g_cf_ready = 0; g_cf_n_last = -1; g_cf_err = 0; g_cf_try = 0;
    g_cf_tries = 0; g_cf_miss = 0; g_cf_note_at = 0;
    g_cf_host = -1; g_cf_hobj = 0; g_cf_loaded = -1;
}
/* game and own presets: own ones need the host modifier (colorfilter.h) and the own memory block for its params */
static int cf_resolve_all(const struct cf_mem *m) {
    if (!g_own || cf_host_find(m, &g_cf_host, &g_cf_hobj)) g_cf_host = -1;
    g_cf_loaded = -1;
    return cf_resolve(m, CF_PRESETS, CF_N, g_cf_idx, g_cf_host);
}
static void cf_cfg_load(uint32_t *p, uint32_t *s) {
    char b[512]; size_t n = 0; FILE *f = fopen(CFCFG, "r");
    if (f) { n = fread(b, 1, sizeof b - 1, f); fclose(f); }
    b[n] = 0;
    if (cf_cfg_parse(b, p, s)) { *p = 0; *s = 0; }
    if (*p >= (uint32_t)CF_N) *p = 0;
    if (*s > 10) *s = 10;
}
static void cf_cfg_save(uint32_t p, uint32_t s) {
    char b[256]; FILE *f = fopen(CFCFG, "w");
    if (!f) { lg("Color filter: cannot write " CFCFG); return; }
    cf_cfg_format(b, sizeof b, p, s); fputs(b, f); fclose(f);
}
static void cf_tick(void) {
    if (!g_game) return;
    struct cf_mem m = { cf_prd, cf_pwr, NULL, g_base };
    int rows = row_here(CFROW_TITLE_0, joaat_l("vip_color_filter")) && row_here(CFROW_TITLE_1, joaat_l("vip_filter_strength"));
    g_cf_miss = rows ? 0 : g_cf_miss + 1;
    if (g_cf_miss >= 3) { cf_step(&m, &g_cf, -1, 0.0f); return; }
    if (!rows) return;                       /* a missed read: keep the filter as it is */
    int64_t t = now_ms();
    if (t >= g_cf_try) {                     /* once a second: modifier table stable for 1 s, then the presets */
        g_cf_try = t + 1000;
        int n = cf_mods_count(&m);
        if (!g_cf_ready) {
            if (g_own_pending) return;                       /* own presets need the own memory block: made first */
            g_cf_tries++;
            if (n <= 0 || n != g_cf_n_last) {
                g_cf_n_last = n;
                if (g_cf_tries == 60) { lg("Color filter: modifier table not ready after 60 s"); notify("Color filter not ready"); }
                return;
            }
            int ok = cf_resolve_all(&m);
            if (ok < CF_N - 1 && g_cf_tries < 30) return;       /* table may still be filling: try again */
            lg("Color filter: %d modifiers, %d of %d presets found, host modifier %d", n, ok, CF_N - 1, g_cf_host);
            for (int i = 1; i < CF_N; i++) if (g_cf_idx[i] < 0) {
                if (CF_PRESETS[i].kind == CF_VARS) lg("  preset '%s' not available: no empty modifier to put it on", CF_PRESETS[i].name);
                else lg("  preset '%s' (%08x) not found", CF_PRESETS[i].name, CF_PRESETS[i].hash);
            }
            uint32_t p, s; cf_cfg_load(&p, &s);  /* the game does not keep our rows: put the player's choice back */
            phys_rw(g_base + CFROW_VAL_0, &p, 4, 1); phys_rw(g_base + CFROW_VAL_1, &s, 4, 1);
            lg("Color filter: restored preset %u strength %u", p, s);
            if (cf_adopt(&m, &g_cf, g_cf_idx, CF_N)) lg("Color filter: took back the filter left in the slot (modifier %d)", g_cf.idx);
            g_cf_ready = 1;
        } else if (n > 0 && n != g_cf_n_last) {             /* table rebuilt (e.g. a load): indices may have moved */
            g_cf_n_last = n;
            int ok = cf_resolve_all(&m);
            lg("Color filter: modifier table changed (%d), %d of %d presets found", n, ok, CF_N - 1);
        }
    }
    if (!g_cf_ready) return;
    uint32_t p = 0, s = 0;
    if (phys_rw(g_base + CFROW_VAL_0, &p, 4, 0) || phys_rw(g_base + CFROW_VAL_1, &s, 4, 0)) return;
    uint32_t p0 = p, s0 = s;
    int f = cf_ui_update(&g_cfu, &p, &s, t, CF_N);
    if (p != p0) phys_rw(g_base + CFROW_VAL_0, &p, 4, 1);
    if (s != s0) phys_rw(g_base + CFROW_VAL_1, &s, 4, 1);
    if (f & (CF_UI_PRESET | CF_UI_STRENGTH)) {
        g_cf_note_at = t + 500;              /* one notification once the row stops moving */
        lg("Color filter row: preset %u (%s) strength %u", p, CF_PRESETS[p].name, s);
    }
    if (g_cf_note_at && t >= g_cf_note_at) {
        g_cf_note_at = 0;
        if (!p) notify("Color filter: Off");
        else if (g_cf_idx[p] < 0) notify("Color filter: %s not available", CF_PRESETS[p].name);
        else notify("Color filter: %s %u%%", CF_PRESETS[p].name, cf_strength(CF_PRESETS, CF_N, p, s) * 10);
    }
    if (f & CF_UI_SAVE) cf_cfg_save(p, s);
    if (p && CF_PRESETS[p].kind == CF_VARS && g_cf_idx[p] >= 0 && g_cf_loaded != (int)p) {
        if (cf_host_set(&m, g_cf_hobj, CF_PRESETS[p].vars, CF_PRESETS[p].nvars)) { lg("Color filter: host not writable"); return; }
        g_cf_loaded = (int)p;
    }
    int ev = cf_step(&m, &g_cf, p ? g_cf_idx[p] : -1, (float)cf_strength(CF_PRESETS, CF_N, p, s) / 10.0f);
    if (ev == CF_EV_YIELD) lg("Color filter: the game uses the slot (modifier %d), stepping aside", g_cf.game_idx);
    else if (ev == CF_EV_RESUME) lg("Color filter: slot free again, filter back on");
    else if (ev == CF_EV_ERR) { if (!g_cf_err) lg("Color filter: override slot not readable / writable"); g_cf_err = 1; }
    else g_cf_err = 0;
}
static void rows_tick(void) {
    vip_rows_tick(code_is(0x151bf25u, "e9d6e4a407cccc"));   /* Weather fix 3.3 site in place */
    tog_tick();
    uw_tick();
    mb_tick();
    hz_tick();
    fc_tick();
    gy_tick();
    rc_tick();
}
/* ------------------------------------------------------------ resident loop: fov.txt, with or without the game */
/* once a second: read fov.txt and (game running + cave present) write a new value */
/* once a second while the game runs: make the own memory block once the game has finished starting (timecycle modifier
   table filled and the same count two seconds running), then apply the enabled patches that live in it */
static void own_tick(void) {
    static int last_n = -1;
    if (!g_own_pending) { last_n = -1; return; }
    struct cf_mem m = { cf_prd, cf_pwr, NULL, g_base };
    int n = cf_mods_count(&m);
    if (n <= 0 || n != last_n) { last_n = n; return; }
    int r = own_ensure(g_pid, g_base);
    if (r < 0) return;                                  /* libkernel not there yet (cannot happen this late): again */
    g_own_pending = 0; last_n = -1;
    int ng = sizeof GROUPS / sizeof GROUPS[0], ok = 0, bad = 0;
    for (int i = 0; i < ng; i++) {
        const struct pgroup *g = &GROUPS[i];
        if (!g_on[i] || !in_own(g)) continue;
        int st = g_own ? group_state(g_base, g) : S_FAIL;
        if (st == S_DONE) { lg("%s: already in place (own memory block)", g->name); continue; }
        if (st != S_ORIG || apply_group(g_base, g)) { lg("%s: SKIPPED (own memory block %s, state %d)", g->name, g_own ? "there" : "not made", st); bad++; continue; }
        lg("%s: applied (own memory block)", g->name); ok++;
    }
    if (ok) memset(g_tog_last, 0xff, sizeof g_tog_last);   /* VI-PATCH rows show the new state (Gyro Aim row: on) */
    if (bad) notify("%d patches could not be added (see payload.log)", bad);
}
static void fov_tick(void) {
    int t, p;
    fpfov_tick();                            /* VI-PATCH > Camera > First Person FOV row -> g_fp_pct (100 = Off) */
    dm_tick();                               /* VI-PATCH > Gore > Dismemberment row (1.9.4) */
    radvol_tick();                           /* VI-PATCH > Experimental > Radio Volume row -> player "vol N" */
    fov_read(&t, &p);
    if (g_game) rows_tick();
    /* third-person FOV menu row removed (user 2026-11-29: value not stable); third person follows fov.txt only */
    if (!g_game || !g_cave || (t == g_mem_t && p == g_mem_p)) return;
    int first = !g_mem_t, tch = t != g_mem_t;
    if (!fov_write(t, p)) {
        if (!first && tch) notify("FOV %d%%", t);   /* fov.txt edit while playing (the FP row notifies itself) */
        lg("FOV: third person %d%%, first person %d%%", t, p);
    } else { g_mem_t = t; g_mem_p = p; }                           /* failed: do not retry every second */
}
/* game running: follow fov.txt until the game closes. The view cave is checked every 5 s; values are
   written only while the FOV group bytes are exactly ours (our group, or the XML FOV / Ultrawide v0.4 entries).
   Any other content there (e.g. the v1 slider test cave) = nothing is written. */
static void game_loop(pid_t pid, uint64_t base, const struct pgroup *fovg) {
    int64_t cave_at = 0;
    g_pid = pid; g_base = base; g_game = 1; g_cave = 0; g_mem_t = g_mem_p = 0; g_own_last = 0xffffffffu; memset(g_tog_last, 0xff, sizeof g_tog_last); g_uw_last = -1; g_mb_on = -1; g_mb_saved = 0; g_hz_state = 0; g_hz_nre = 0; g_pad_state = 0; g_hz_arms = 0; g_rows_reset = 0; g_wx_last = 0; g_td_last = 0; g_sn_last = 0; g_fc_init = 0; g_gy_init = 0;
    g_gyr_last = -1; g_fpfov_last = -1; g_rv_last = -1;   /* new game: the rows start empty, put the saved values back */
    g_rc_state = 0; g_rc_stable = 0; g_rc_obj = 0; g_rc_play = 0; g_rc_cap = 0; g_ri = 0; g_ri_target = 0xFFFF; g_ri_st = 0; g_rw_cb = 0; g_rw_note = 0; g_rw_entry = -1; g_ri_blank = 0; g_lbl_obj = 0; g_lbl_orig = 0; g_lbl_last[0] = 0; g_lbl_pre = 0; g_lbl_on = 0; g_ic = 0; g_ic_tex = 0; g_ic_orig = 0; g_ic_slot = 0; g_ic_img = 0; g_ri_iconkey = 0; g_ip = 0; g_fic_n = 1; g_fic_i = 0; g_fold = 0; g_ip_pinned = 0; memset(g_fic_tex, 0, sizeof g_fic_tex); memset(g_fic_img, 0, sizeof g_fic_img); memset(g_fic_ui, 0, sizeof g_fic_ui);
    lv_reset(); memset(g_rbm, 0, sizeof g_rbm); g_rbm_dirty = 1; g_lv_mute = 0xFFFF; g_lv_blankhop = 0;
    cf_reset();
    for (;;) {
        int64_t t0 = now_ms();
        if (find_gta() != g_pid) break;
        if (fovg && t0 >= cave_at) {
            cave_at = t0 + 5000;
            int c = group_state(g_base, fovg) == S_DONE;
            if (c != g_cave) lg(c ? "FOV: view cave present, following " FOVCFG : "FOV: view cave not present, nothing is written");
            g_cave = c;
        }
        own_tick();
        fov_tick();
        int alive = 1;
        int64_t fast_at = now_ms() + 250, cf_at = 0;
        for (int64_t wait; (wait = t0 + 1000 - now_ms()) > 0;) {   /* pad every 50 ms, Color filter every 100 ms, rc_fast every 250 ms */
            usleep((useconds_t)(wait < 50 ? wait : 50) * 1000);
            if (proc_cr3(g_pid) != g_cr3) { alive = 0; break; }   /* game gone: never walk its freed page tables */
            rc_pad();
            if (g_game && g_rc_state == 2 && g_ri == 1) ri_label();   /* new song text within 50 ms (was 250 ms) */
            lv_tick();
            if (now_ms() >= cf_at) { cf_at = now_ms() + 100; cf_tick(); }
            if (now_ms() >= fast_at) { fast_at = now_ms() + 250; rc_fast(); }
        }
        if (!alive) break;
    }
    g_game = g_cave = 0; g_mem_t = g_mem_p = 0; g_own = g_own_pending = 0;
    if (g_rc_play) { player_cmd("pause"); g_rc_play = 0; lg("Radio: game closed while Custom played: player pause"); }
    lg("GTA VI closed: waiting for the next launch");
}
/* game not running: wait for it (checked every 20 ms, as before, so Skip intro logos is in time) */
static pid_t wait_game(void) {
    int64_t next = 0;
    for (;;) {
        pid_t pid = find_gta();
        if (pid > 0) return pid;
        if (now_ms() >= next) { next = now_ms() + 1000; fov_tick(); }
        usleep(20000);
    }
}

/* patch the game that just started (or was already running); returns its eboot base, 0 = not reachable */
static uint64_t patch_game(pid_t pid, int n) {
    uint64_t base = 0;
    for (int i = 0; i < 4000 && !(base = eboot_base(pid)); i++) usleep(5000);
    for (int i = 0; i < 1000 && !(g_cr3 = proc_cr3(pid)); i++) usleep(10000);
    lg("GTA pid %d base 0x%llx cr3 %llx", pid, (unsigned long long)base, (unsigned long long)g_cr3);
    if (!base || !g_cr3) { notify("could not reach the game"); return 0; }
    /* own memory block: made later by own_tick, always (Gyro aim can be switched on live from its row, Color filter's
       own presets use it); patches that live in it are applied then */
    g_own = 0; g_own_pending = 1;

    int ok = 0, already = 0, skipped = 0, later = 0;
    int st[32];
    /* wait until the code is loaded: every group either original or already patched (max 60 s) */
    for (int t = 0; t < 3000; t++) {
        int ready = 1;
        for (int i = 0; i < n; i++) { if (!g_on[i] || (in_own(&GROUPS[i]) && !g_own)) continue; st[i] = group_state(base, &GROUPS[i]); if (st[i] == S_FAIL || st[i] == S_MIXED) ready = 0; }
        if (ready) break;
        usleep(20000);
    }
    for (int i = 0; i < n; i++) {
        const struct pgroup *g = &GROUPS[i];
        if (!g_on[i]) continue;
        if (g->l == gV) {                 /* FOV and Ultrawide share the projection hook: Ultrawide wins */
            int uw = 0;
            for (int j = 0; j < n; j++) if (g_on[j] && (GROUPS[j].l == gW21 || GROUPS[j].l == gW32)) uw = 1;
            if (uw) { lg("%s: off (an Ultrawide patch is on; they can't be used together)", g->name); continue; }
        }
        if (in_own(g)) { lg("%s: later, once the game has started (own memory block)", g->name); later++; continue; }
        if (g->l == g_names && base != 0x400000) { lg("%s: SKIPPED (eboot base is not 0x400000)", g->name); skipped++; continue; }
        if (st[i] == S_ORIG) st[i] = group_state(base, g);   /* re-check: an earlier patch may share these bytes */
        if (st[i] == S_DONE) { lg("%s: already in place", g->name); already++; continue; }
        if (st[i] != S_ORIG) { lg("%s: SKIPPED (bytes are not 01.002.001 originals, state %d)", g->name, st[i]); skipped++; continue; }
        if (apply_group(base, g)) { skipped++; continue; }
        lg("%s: applied", g->name); ok++;
        if (g->l == gNB) {                     /* No Bloom alone needs No lens flare's force line (shared) */
            struct pgroup f = { "", 0, 1, &gL[2] };
            if (group_state(base, &f) == S_ORIG && !apply_group(base, &f)) lg("No Bloom: force line added");
        }
        if (!strcmp(g->name, "60 FPS") || !strcmp(g->name, "40 FPS")) {   /* game already running: refresh the frame time it computed at 30 */
            uint32_t us = 1000000 / (g->name[0] == '4' ? 40 : FPS);
            phys_rw(base + 0xe3be220, &us, 4, 1);
            if (g->name[0] == '4') { uint8_t lock = 3; phys_rw(base + 0xe7bbb08, &lock, 1, 1); }   /* 3 vblanks at 120 Hz = 40 */
        }
    }
    if (skipped) notify("%d patches applied, %d skipped (see /data/vi-patch/payload.log)", ok + already, skipped);
    else notify("%d patches applied", ok + already);
    lg("done: %d applied, %d already, %d skipped, %d later", ok, already, skipped, later);
    return base;
}

#include <sys/time.h>
int main(void) {
    struct sockaddr_in sa; int lock = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&sa, 0, sizeof sa); sa.sin_family = AF_INET; sa.sin_port = htons(LOCK_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (lock < 0 || bind(lock, (struct sockaddr *)&sa, sizeof sa)) { notify("already running"); return 1; }
    syscall(SYS_thr_set_name, -1, "vi-patch.elf");
    mkdir(DIR_, 0777);
    g_log = fopen(DIR_ "/payload.log", "w");
    lg("VI-Patch Payload v%s fw %08x", VERSION, kernel_get_fw_version());

    int ng = sizeof GROUPS / sizeof GROUPS[0];
    const struct pgroup *fovg = NULL;
    for (int i = 0; i < ng; i++) if (!strcmp(GROUPS[i].name, "FOV")) fovg = &GROUPS[i];
    load_config(ng);
    for (int i = 0; i < ng; i++) lg("%s=%d", GROUPS[i].name, g_on[i]);
    if (hz_wanted() && !access(DIR_ "/hfr_shellcore.on", F_OK)) hfr_shellcore();   /* ShellCore HFR port: opt-in only (file hfr_shellcore.on) */       /* 120 Hz: let ShellCore keep the app's 120 Hz mode (PS Patch System port) */
    int ft, fp; fov_read(&ft, &fp);          /* writes a default fov.txt if there is none */
    lg("fov.txt: %d%% / %d%%", ft, fp);
    player_start();                          /* radio player (own process), when music exists */
    player_cmd("pause");                     /* an already running player may still be playing */

    /* stays running until the console is turned off or rest mode ends the process: every GTA VI launch is
       patched again, and fov.txt is followed while the game runs */
    pid_t pid = find_gta();
    if (pid < 0) notify("ready. Start GTA VI now.");
    for (;;) {
        if (pid < 0) {
            pid = wait_game();
            load_config(ng);                 /* the game just started: read vipatch.txt again (edited while we waited) */
            for (int i = 0; i < ng; i++) lg("now %s=%d", GROUPS[i].name, g_on[i]);
            player_restart();                /* rescan: music added / USB plugged in while we waited */
        }
        if (hz_wanted() && !kill(pid, SIGSTOP)) {   /* early, before the game opens the screen / sets up memory */
            g_pid = pid; g_cr3 = 0;
            if (hz_wanted()) hz_install(pid);          /* 120 Hz: hook sceVideoOutOpen */
            kill(pid, SIGCONT);
        }
        uint64_t base = patch_game(pid, ng);
        game_loop(pid, base, base ? fovg : NULL);
        pid = -1;
    }
}
