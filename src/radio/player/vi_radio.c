// VI-Patch radio player (vi-radio.elf): plays your music (mp3 / flac / wav / ogg) through the VI-Patch speaker
// service in SceShellUI (UDP 127.0.0.1:9110, see svc/vi_radio_svc.c). Starts the service itself if needed.
//   music:    /data/vi-patch/radio/  and  /mnt/usb0..7/radio/
//   settings: /data/vi-patch/radio/radio.txt   (mode=car|always, shuffle=1, volume=70)
//   control:  UDP 127.0.0.1:9112 (for the VI-PATCH Settings rows) or /data/vi-patch/radio/cmd.txt (fallback):
//             next | prev | pause | resume | stop | vol N | mode car|always | status (UDP only: reply line)
//   mode=car: plays only while the player is in a vehicle (read from GTA VI's memory), mode=always: everywhere.
//   log:      /data/vi-patch/radio/radio.log   (also the service's lines from UDP 9119)
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "decoders.h"
#include "../svc/vr_inject.h"
#include "onion/proc_dmap.h"

#define DIR_      "/data/vi-patch/radio"
#define LOCK_PORT 9118
#define MAXT      4096
#define CHUNK     2048                         // decoded frames per read
#define PKT       512                          // stereo frames per UDP packet
#define HIGH      (48000 * 8 / 10)             // keep at most 0.8 s queued in the service

typedef struct { char pad[45]; char msg[3075]; } notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);
int sceKernelGetAppInfo(int pid, void *info);

struct vr_hdr { char magic[4]; uint8_t type, flags; uint16_t reserved; uint32_t seq; };

static FILE *g_log;
static int g_sock = -1, g_logsock = -1;
static struct sockaddr_in g_to;
static uint32_t g_seq;

static void L(const char *fmt, ...) {
    if (!g_log) return;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    fprintf(g_log, "[%ld.%03ld] ", (long)ts.tv_sec, ts.tv_nsec / 1000000);
    va_list a;
    va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    va_end(a);
    fputc('\n', g_log);
    fflush(g_log);
}
static void Ls(const char *s) { L("%s", s); }
static void notify(const char *fmt, ...) {
    notify_t n;
    memset(&n, 0, sizeof n);
    va_list a;
    va_start(a, fmt);
    vsnprintf(n.msg, sizeof n.msg, fmt, a);
    va_end(a);
    L("NOTE %s", n.msg);                       /* log only: no on-screen notifications (user 2026-12-01) */
}
static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* radio inject (RADIO-INJECT.md, default; /data/vi-patch/radio/tv.txt = old TV path): the music goes into the game's own wave player
   through a ring in game memory instead of the ShellUI TV service. */
static int g_inject;
static void ri_pkt(uint8_t type, const void *data, int bytes);
static void pkt(uint8_t type, const void *data, int bytes) {
    if (g_inject) { ri_pkt(type, data, bytes); return; }
    static uint8_t b[sizeof(struct vr_hdr) + PKT * 4];
    struct vr_hdr h = {{'V', 'R', 'A', 'D'}, type, 0, 0, g_seq++};
    memcpy(b, &h, sizeof h);
    if (bytes) memcpy(b + sizeof h, data, bytes);
    sendto(g_sock, b, sizeof h + bytes, 0, (struct sockaddr *)&g_to, sizeof g_to);
}
static void set_volume(int v) { uint32_t u = v < 0 ? 0 : v > 100 ? 100 : (uint32_t)v; pkt(5, &u, 4); }

// frames queued in the service, -1 = no answer
static long ping(void) {
    pkt(4, NULL, 0);
    char r[64];
    ssize_t n = recv(g_sock, r, sizeof r - 1, 0);
    if (n <= 4 || memcmp(r, "PONG", 4)) return -1;
    r[n] = 0;
    return strtol(r + 5, NULL, 10);
}
static void drain_service_log(void) {
    char b[600];
    ssize_t n;
    while (g_logsock >= 0 && (n = recv(g_logsock, b, sizeof b - 1, MSG_DONTWAIT)) > 0) {
        b[n] = 0;
        if (n && b[n - 1] == '\n') b[n - 1] = 0;
        L("%s", b);
    }
}

// ---------------- settings + playlist ----------------
static int g_shuffle = 1, g_volume = 70, g_mode_car = 1;
static int g_user_pause;                      /* defined below (= 1: starts Off); declared here for autostart= */
static void load_settings(void) {
    FILE *f = fopen(DIR_ "/radio.txt", "r");
    if (!f) {
        if ((f = fopen(DIR_ "/radio.txt", "w"))) {
            fprintf(f, "# VI-Patch radio. Put music (mp3 / flac / wav / ogg) in /data/vi-patch/radio/ or USB:/radio/\n# mode=car: only in vehicles (pauses on foot), mode=always: everywhere\nmode=car\nshuffle=1\nvolume=70\n# autostart=1: play right away; 0: wait for Radio -> On in the VI-PATCH tab\nautostart=0\n");
            fclose(f);
        }
        return;
    }
    char l[128];
    while (fgets(l, sizeof l, f)) {
        if (!strncmp(l, "shuffle=", 8)) g_shuffle = atoi(l + 8) != 0;
        else if (!strncmp(l, "volume=", 7)) g_volume = atoi(l + 7);
        else if (!strncmp(l, "mode=", 5)) g_mode_car = strncmp(l + 5, "always", 6) != 0;
        else if (!strncmp(l, "autostart=", 10)) g_user_pause = atoi(l + 10) == 0;
    }
    fclose(f);
}
static char *g_tracks[MAXT];
static int g_nt;
static void scan(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && g_nt < MAXT) {
        if (e->d_name[0] == '.' || !vr_is_audio(e->d_name)) continue;
        char p[512];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        g_tracks[g_nt++] = strdup(p);
    }
    closedir(d);
}
static int cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static const char *title_of(const char *p, char *out, size_t n) {
    const char *b = strrchr(p, '/');
    snprintf(out, n, "%s", b ? b + 1 : p);
    char *dot = strrchr(out, '.');
    if (dot) *dot = 0;
    return out;
}

// ---------------- commands ----------------
enum { C_NONE, C_NEXT, C_PREV, C_STOP };
static int g_paused;                           // what the service was told (user pause OR auto pause)
static int g_user_pause = 1, g_auto_pause;   /* starts Off: plays only after Radio -> On (VI-PATCH tab / resume), unless autostart=1 */
static void apply_pause(void) {
    int eff = g_user_pause || g_auto_pause;
    if (eff == g_paused) return;
    g_paused = eff;
    pkt(eff ? 6 : 7, NULL, 0);
}
static double g_cmd_t;
static int g_ctl = -1;                         // UDP 127.0.0.1:9112 control port (VI-PATCH Settings rows)
static int g_cur;                              // playlist index now playing
static char g_title[256];
static void apply_mode(void);
static int do_cmd(const char *c) {
    if (!strncmp(c, "mode", 4)) {
        const char *m = c + 4;
        while (*m == ' ') m++;
        g_mode_car = strncmp(m, "always", 6) != 0;
        apply_mode();
        notify("📻 mode: %s", g_mode_car ? "in vehicles" : "everywhere");
        return C_NONE;
    }
    if (!strncmp(c, "next", 4)) return C_NEXT;
    if (!strncmp(c, "prev", 4)) return C_PREV;
    if (!strncmp(c, "stop", 4)) return C_STOP;
    if (!strncmp(c, "pause", 5)) { g_user_pause = 1; apply_pause(); notify("📻 paused"); }
    else if (!strncmp(c, "resume", 6)) { g_user_pause = 0; apply_pause(); notify("📻 playing"); }
    else if (!strncmp(c, "vol", 3)) { g_volume = atoi(c + 3); set_volume(g_volume); notify("📻 volume %d", g_volume); }
    return C_NONE;
}
static int poll_cmd(void) {
    int r = C_NONE;
    char c[128];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t n;
    while (r == C_NONE && g_ctl >= 0 && (n = recvfrom(g_ctl, c, sizeof c - 1, MSG_DONTWAIT, (struct sockaddr *)&from, &fl)) > 0) {
        c[n] = 0;
        while (n && (c[n - 1] == '\n' || c[n - 1] == '\r')) c[--n] = 0;
        L("ctl: %s", c);
        if (!strncmp(c, "status", 6)) {
            char a[400];
            int m = snprintf(a, sizeof a, "%s %d/%d vol %d mode %s %s", g_paused ? "paused" : "playing", g_cur + 1, g_nt,
                             g_volume, g_mode_car ? "car" : "always", g_title);
            sendto(g_ctl, a, m, 0, (struct sockaddr *)&from, fl);
            continue;
        }
        r = do_cmd(c);
    }
    if (r != C_NONE || now_s() - g_cmd_t < 0.5) return r;
    g_cmd_t = now_s();
    drain_service_log();
    FILE *f = fopen(DIR_ "/cmd.txt", "r");
    if (!f) return C_NONE;
    if (!fgets(c, sizeof c, f)) c[0] = 0;
    fclose(f);
    unlink(DIR_ "/cmd.txt");
    return do_cmd(c);
}

// ---------------- the game: "in a vehicle" (GTA VI PPSA38500 v01.002.001) ----------------
#define TITLE        "PPSA38500"
#define RVA_PED      0xDCDBCB0u   // player ped (PLAYER_PED_ID 0x6C7C1D0 reads it)                        [seen]
#define RVA_ECS_STR  0xDCECE4Cu   // ECS: u32 component slots per entity                                  [seen in 0x11560]
#define RVA_ECS_WRD  0xDCECE58u   // ECS: u16 component index per (entity, slot)                          [seen in 0x11560]
#define RVA_ECS_TBL  0xDCECE68u   // ECS: per slot {base +0, stride +8}; slot 0x47 at +0x470/+0x478       [seen in 0x11560]
#define ECS_SLOT_VEH 0x47         // the component GET_VEHICLE_PED_IS_IN (0x6AEEB50) reads via 0x11560     [seen]
#define VEH_FLAG_IN  0x20         // comp+0x10 bit 0x20 -> vehicle at comp+0x8A8 ("in a vehicle")          [seen code, meaning likely]
static pid_t g_gpid = -1;
static uint64_t g_gbase;
static double g_gchk, g_gpoll, g_vpoll;
static int g_inveh = -1;                       // -1 unknown / no game, 0 on foot, 1 in a vehicle
static int title_of_pid(pid_t pid, char out[16]) {
    uint8_t info[0x100];
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info)) return -1;
    for (size_t i = 0; i + 9 <= sizeof info; i++) {
        size_t k;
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
    size_t sz = 0;
    uint8_t *buf, *p;
    pid_t found = -1;
    char tid[16];
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !(buf = malloc(sz))) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0)) { free(buf); return -1; }
    for (p = buf; p < buf + sz;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0) break;
        p += ki->ki_structsize;
        if (ki->ki_pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9)) continue;
        if (!title_of_pid(ki->ki_pid, tid) && !strcmp(tid, TITLE)) { found = ki->ki_pid; break; }
    }
    free(buf);
    return found;
}
static int grd(uint64_t va, void *dst, size_t n) { return g_gpid >= 0 && onion_proc_copyout(g_gpid, va, dst, n) == 0; }
static int gwr(uint64_t va, const void *src, size_t n) { return g_gpid >= 0 && onion_proc_copyin(g_gpid, va, src, n) == 0; }

// ---------------- radio inject: ring in game memory (runs/radioinject/ri.c, state at RVA 0xE7C6E00) ----------------
#define RI_STATE  0xE7C6E00u
#define RI_MAGIC  0x44415249u                  /* "IRAD", written by the payload */
#define RI_NFR    65536u                       /* ring frames */
#define RI_BLK    0xC00u                       /* the cave's block before the ring data */
#define RI_HIGH   (48000 * 3 / 10)             /* keep 0.3 s queued in the game */
struct ri_st { uint64_t mallocfn, ring; uint32_t wpos, rpos, target, clock; float gain; uint32_t have, lock, ver; };
static uint64_t g_ri_ring;                     /* ring we are writing to (0 = not ready) */
static uint32_t g_ri_w;                        /* our write position (frames) */
static uint32_t g_ri_flush;
static double g_ri_log;
#define RI_TITLE  0xE7C6CC0u                   /* song line text (192 B), shown under Custom through names key VIP_RADIO_SONG */
static char g_ri_title[192];
static void ri_title(void) {                   /* the current song name into the game (also after the game cleared it) */
    if (g_gpid < 0) return;
    size_t n = strnlen(g_ri_title, sizeof g_ri_title - 1);
    char b[192]; memcpy(b, g_ri_title, n); b[n] = 0;
    gwr(g_gbase + RI_TITLE, b, n + 1);
}
static int ri_state(struct ri_st *st) {
    return grd(g_gbase + RI_STATE, st, sizeof *st) && st->ver == RI_MAGIC;
}
static void ri_gain(void) {
    float gn = (float)(g_volume < 0 ? 0 : g_volume > 100 ? 100 : g_volume) / 100.0f / 32768.0f;
    gwr(g_gbase + RI_STATE + 0x20, &gn, 4);
}
/* frames queued in the game, -1 = no ring yet (payload not installed / game not running) */
static long ri_fill(void) {
    struct ri_st st;
    if (g_gpid < 0 || !ri_state(&st) || !st.ring) { g_ri_ring = 0; return -1; }
    if (st.ring != g_ri_ring) {                /* new ring (game start): continue where the cave reads */
        g_ri_ring = st.ring; g_ri_w = st.rpos;
        gwr(g_gbase + RI_STATE + 0x10, &g_ri_w, 4);
        ri_gain();
        ri_title();
        L("inject: ring %llx, read pos %u, target %x", (unsigned long long)st.ring, st.rpos, st.target);
    }
    if (now_s() - g_ri_log > 60) {
        g_ri_log = now_s();
        ri_title();
        uint32_t c[4] = {0}; grd(g_gbase + RI_STATE + 0x30, c, 16);
        L("inject: w %u r %u target %x calls %u hits %u under %u allocs %u", g_ri_w, st.rpos, st.target, c[0], c[1], c[2], c[3]);
    }
    uint32_t q = g_ri_w - st.rpos;
    if (q > RI_NFR) {                          /* the cave restarted from our position: start again there */
        g_ri_w = st.rpos; gwr(g_gbase + RI_STATE + 0x10, &g_ri_w, 4); q = 0;
    }
    return (long)q;
}
static void ri_pkt(uint8_t type, const void *data, int bytes) {
    if (type == 5) { ri_gain(); return; }      /* volume: g_volume is already set */
    if (type == 8) {                           /* next / previous: drop what is queued */
        g_ri_flush++; gwr(g_gbase + RI_STATE + 0x40, &g_ri_flush, 4); return;
    }
    if (type != 2 || !g_ri_ring || bytes <= 0) return;
    const uint8_t *p = data;
    uint32_t n = (uint32_t)bytes / 4;
    while (n) {
        uint32_t at = g_ri_w & (RI_NFR - 1), k = RI_NFR - at < n ? RI_NFR - at : n;
        if (!gwr(g_ri_ring + RI_BLK + (uint64_t)at * 4, p, (size_t)k * 4)) { L("inject: ring write failed"); g_ri_ring = 0; return; }
        g_ri_w += k; p += k * 4; n -= k;
    }
    gwr(g_gbase + RI_STATE + 0x10, &g_ri_w, 4);
}
// 1 in a vehicle, 0 on foot, -1 unknown (no player ped yet / loading)
static int in_vehicle(void) {
    uint64_t ped = 0, words = 0, tbl = 0, cbase = 0, cstride = 0;
    uint32_t id = 0, slots = 0, fl = 0;
    uint16_t w = 0;
    if (!grd(g_gbase + RVA_PED, &ped, 8) || !ped || !grd(ped + 0x9C, &id, 4)) return -1;
    if ((id & 0x3E0000) != 0x60000) return -1;
    if (!grd(g_gbase + RVA_ECS_STR, &slots, 4) || !grd(g_gbase + RVA_ECS_WRD, &words, 8) || !words) return -1;
    uint32_t idx = (id & 0x1FFFF) * slots + ECS_SLOT_VEH;
    if (!grd(words + (uint64_t)idx * 2, &w, 2)) return -1;
    if (w == 0xFFFF) return 0;                 // no such component: on foot
    if (!grd(g_gbase + RVA_ECS_TBL, &tbl, 8) || !tbl) return -1;
    if (!grd(tbl + ECS_SLOT_VEH * 0x10, &cbase, 8) || !grd(tbl + ECS_SLOT_VEH * 0x10 + 8, &cstride, 8)) return -1;
    if (!grd(w * cstride + cbase + 0x10, &fl, 4)) return -1;
    return (fl & VEH_FLAG_IN) ? 1 : 0;
}
static int poll_game(void) {
    double t = now_s();
    if (t - g_gpoll < 0.25) return C_NONE;     // 4 reads a second
    g_gpoll = t;
    if (g_gpid < 0 || t - g_gchk > 3.0) {     // (re)find GTA VI every 3 s
        g_gchk = t;
        pid_t p = find_gta();
        if (p != g_gpid) {
            g_gpid = p;
            g_inveh = -1;
            g_gbase = 0x400000;
            if (p >= 0) L("game: GTA VI pid %d (eboot base 0x400000, as in every VI-Patch log)", (int)p);
            else L("game: GTA VI not running");
        }
    }
    if (g_gpid < 0) { g_auto_pause = g_mode_car && !g_inject; apply_pause(); return C_NONE; }
    if (t - g_vpoll >= 0.25) {
        g_vpoll = t;
        int v = in_vehicle();
        if (v >= 0 && v != g_inveh) { L("vehicle: %s", v ? "in" : "out"); g_inveh = v; }
    }
    g_auto_pause = g_mode_car && g_inveh != 1 && !g_inject;   /* inject: the game decides where it is heard */
    apply_pause();
    return C_NONE;
}

static void apply_mode(void) {
    g_auto_pause = g_mode_car && (g_gpid < 0 || g_inveh != 1) && !g_inject;
    apply_pause();
}

// waits until the service has room (or a command arrives)
static int wait_room(void) {
    for (;;) {
        int c = poll_cmd();
        if (!c) c = poll_game();
        if (c) return c;
        if (g_paused) { usleep(20000); continue; }
        if (g_inject) {                        /* no ring yet: wait (the cave allocates it on its first call) */
            long q = ri_fill();
            if (q >= 0 && q < RI_HIGH) return C_NONE;
            usleep(q < 0 ? 100000 : 20000);
            continue;
        }
        long q = ping();
        if (q < 0 || q < HIGH) return C_NONE;
        usleep(20000);
    }
}

// plays one track; returns the command that ended it (C_NONE = track finished)
static int play(const char *path) {
    unsigned rate = 0, ch = 0;
    vr_dec *d = vr_open(path, &rate, &ch);
    if (!d) { L("cannot open %s", path); return C_NONE; }
    notify("📻 %s", title_of(path, g_title, sizeof g_title));
    if (g_inject) { snprintf(g_ri_title, sizeof g_ri_title, "%s", g_title); ri_title(); }
    L("playing %s (%u Hz, %u ch)", path, rate, ch);
    static int16_t in[CHUNK * 8];
    static int16_t src[(CHUNK + 1) * 2];
    static int16_t out[PKT * 2];
    double step = rate / 48000.0, pos = 0;
    int k = 0, have_last = 0, cmd = C_NONE;
    for (;;) {
        long got = vr_read(d, in, CHUNK);
        if (got <= 0) break;
        // src[0] = last frame of the previous chunk, src[1..got] = this chunk, as stereo
        if (!have_last) { src[0] = 0; src[1] = 0; }
        for (long i = 0; i < got; i++) {
            int l = in[i * ch], r = ch > 1 ? in[i * ch + 1] : l;
            src[2 * (i + 1)] = (int16_t)l;
            src[2 * (i + 1) + 1] = (int16_t)r;
        }
        if (!have_last) { src[0] = src[2]; src[1] = src[3]; have_last = 1; }
        for (; pos < (double)got; pos += step) {             // linear resample to 48 kHz
            int i = (int)pos;
            double f = pos - i;
            out[2 * k] = (int16_t)((1 - f) * src[2 * i] + f * src[2 * i + 2]);
            out[2 * k + 1] = (int16_t)((1 - f) * src[2 * i + 1] + f * src[2 * i + 3]);
            if (++k == PKT) {
                if ((cmd = wait_room())) goto done;
                pkt(2, out, PKT * 4);
                k = 0;
            }
        }
        pos -= (double)got;
        src[0] = src[2 * got];
        src[1] = src[2 * got + 1];
    }
    if (k) pkt(2, out, k * 4);
done:
    vr_close(d);
    return cmd;
}

int main(void) {
    mkdir("/data/vi-patch", 0777);
    mkdir(DIR_, 0777);
    g_log = fopen(DIR_ "/radio.log", "w");
    L("VI-Patch radio player v1");

    int lock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in la;
    memset(&la, 0, sizeof la);
    la.sin_family = AF_INET;
    la.sin_port = htons(LOCK_PORT);
    la.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (lock < 0 || bind(lock, (struct sockaddr *)&la, sizeof la)) { notify("📻 radio already running"); return 1; }

    g_logsock = socket(AF_INET, SOCK_DGRAM, 0);
    la.sin_port = htons(9119);
    if (bind(g_logsock, (struct sockaddr *)&la, sizeof la)) { close(g_logsock); g_logsock = -1; }

    g_ctl = socket(AF_INET, SOCK_DGRAM, 0);
    la.sin_port = htons(9112);
    if (bind(g_ctl, (struct sockaddr *)&la, sizeof la)) { L("control port 9112 busy: cmd.txt only"); close(g_ctl); g_ctl = -1; }

    load_settings();
    scan(DIR_);
    for (int u = 0; u < 8; u++) { char p[32]; snprintf(p, sizeof p, "/mnt/usb%d/radio", u); scan(p); }
    if (!g_nt) { notify("📻 no music found in %s or USB:/radio", DIR_); return 1; }
    qsort(g_tracks, g_nt, sizeof g_tracks[0], cmp);
    if (g_shuffle) {
        srand((unsigned)time(NULL));
        for (int i = g_nt - 1; i > 0; i--) { int j = rand() % (i + 1); char *x = g_tracks[i]; g_tracks[i] = g_tracks[j]; g_tracks[j] = x; }
    }
    L("%d tracks, shuffle %d, volume %d, mode %s", g_nt, g_shuffle, g_volume, g_mode_car ? "car" : "always");

    g_inject = access(DIR_ "/tv.txt", F_OK) != 0;   /* default: the game's own radio; tv.txt = old ShellUI TV path */
    if (g_inject) L("inject: music through the game's own radio (wave player), no TV service");
    else if (vr_inject_service(Ls) < 0) { notify("📻 speaker service could not start (radio.log)"); return 1; }

    g_sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct timeval tv = {.tv_sec = 0, .tv_usec = 200 * 1000};
    setsockopt(g_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    memset(&g_to, 0, sizeof g_to);
    g_to.sin_family = AF_INET;
    g_to.sin_port = htons(9110);
    g_to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    set_volume(g_volume);
    pkt(1, NULL, 0);
    apply_pause();                             /* starts Off unless autostart=1 */

    int i = 0;
    for (;;) {
        g_cur = i;
        int c = play(g_tracks[i]);
        if (c == C_STOP) break;
        if (c == C_NEXT || c == C_PREV) pkt(8, NULL, 0);   // drop what is still queued of this track
        i = c == C_PREV ? (i + g_nt - 1) % g_nt : (i + 1) % g_nt;
    }
    pkt(8, NULL, 0);
    pkt(3, NULL, 0);
    notify("📻 radio stopped");
    drain_service_log();
    return 0;
}
