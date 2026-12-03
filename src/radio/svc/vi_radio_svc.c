// VI-Patch radio speaker service - injected into SceShellUI (which has the audio-out budget payloads lack).
// VI-Patch radio speaker service (SceShellUI module): stereo, TV only.
//
//   player  -> 127.0.0.1:9110  "VRAD" packets (below)
//   service -> 127.0.0.1:9119  log lines (ShellUI can't write files; the player saves them)
//
// Packet: "VRAD" + u8 type + u8 flags + u16 reserved + u32 seq + payload
//   1 BEGIN   open the TV output
//   2 PCM     payload = int16 stereo interleaved, 48 kHz
//   3 END     play what is buffered, then close
//   4 PING    reply "PONG <frames buffered> <state> <volume> <born_ms>"   state: 0 idle, 1 playing, 2 paused
//   5 VOLUME  payload u32 0..100 (applied here)
//   6 PAUSE   7 RESUME   8 FLUSH (drop the buffer: skip track)
//   9 QUIT    seq = sender's birth time; a newer copy takes over (injected code can't be unloaded)
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define VR_PORT     9110
#define VR_LOG_PORT 9119
#define GRAIN       256                    // frames per sceAudioOutOutput (5.3 ms)
#define RING_FRAMES (48000 * 4)            // 4 s stereo

struct vr_hdr {
    char magic[4];
    uint8_t type, flags;
    uint16_t reserved;
    uint32_t seq;
};

static int g_log_sock = -1;
static struct sockaddr_in g_log_addr;
static void L(const char *fmt, ...) {
    if (g_log_sock < 0) return;
    char buf[512];
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int n = snprintf(buf, sizeof buf, "[vr-svc %ld.%03ld] ", (long)ts.tv_sec, ts.tv_nsec / 1000000);
    va_list a;
    va_start(a, fmt);
    n += vsnprintf(buf + n, sizeof buf - n - 1, fmt, a);
    va_end(a);
    if (n > (int)sizeof buf - 1) n = sizeof buf - 1;
    buf[n++] = '\n';
    sendto(g_log_sock, buf, n, 0, (struct sockaddr *)&g_log_addr, sizeof g_log_addr);
}

static void *sprx_sym(const char *lib, const char *fn) {
    void *h = dlopen(lib, RTLD_LAZY | RTLD_NOLOAD);
    if (!h) h = dlopen(lib, RTLD_LAZY);
    if (!h) { L("dlopen %s failed", lib); return NULL; }
    void *p = dlsym(h, fn);
    if (!p) L("missing %s::%s", lib, fn);
    return p;
}

static int (*ao_open)(int, int, int, uint32_t, uint32_t, uint32_t);
static int (*ao_output)(int, const void *);
static int (*ao_close)(int);

static int16_t *g_ring;                        // RING_FRAMES * 2 samples
static volatile uint32_t g_wr, g_rd;           // frame counters (mod RING_FRAMES)
static volatile int g_playing, g_end, g_paused, g_quit;
static volatile int g_volume = 70;
static uint32_t g_born;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;

static uint32_t ring_count(void) { return (g_wr - g_rd + RING_FRAMES) % RING_FRAMES; }
static void ring_put(const int16_t *s, int frames) {
    for (int i = 0; i < frames; i++) {
        uint32_t next = (g_wr + 1) % RING_FRAMES;
        if (next == g_rd) break;               // full: drop (the player paces itself on PONG)
        g_ring[2 * g_wr] = s[2 * i];
        g_ring[2 * g_wr + 1] = s[2 * i + 1];
        g_wr = next;
    }
}
static double mono_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void *player(void *arg) {
    (void)arg;
    int tv = -1;
    static int16_t out[GRAIN * 2];
    for (;;) {
        if (g_quit) { if (tv >= 0) ao_close(tv); return NULL; }
        if (!g_playing) {
            if (tv >= 0) { ao_close(tv); tv = -1; L("TV output closed"); }
            usleep(5000);
            continue;
        }
        if (tv < 0) {
            tv = ao_open(0xFF, 0, 0, GRAIN, 48000, 1);   // 0xFF = system user, type 0 main, param 1 = s16 stereo
            L("open TV -> %#x", tv);
            if (tv < 0) { g_playing = 0; continue; }
        }
        uint32_t have = ring_count();
        if (g_paused || have < GRAIN) {
            if (!g_paused && g_end) {          // drained: close
                pthread_mutex_lock(&g_mx);
                g_playing = 0;
                g_end = 0;
                pthread_mutex_unlock(&g_mx);
                ao_output(tv, NULL);
                continue;
            }
            memset(out, 0, sizeof out);        // paused or underrun: silence keeps the output steady
        } else {
            int vol = g_volume;
            for (int i = 0; i < GRAIN; i++) {
                out[2 * i] = (int16_t)(g_ring[2 * g_rd] * vol / 100);
                out[2 * i + 1] = (int16_t)(g_ring[2 * g_rd + 1] * vol / 100);
                g_rd = (g_rd + 1) % RING_FRAMES;
            }
        }
        ao_output(tv, out);                    // blocks ~5.3 ms per grain = real-time pacing
    }
    return NULL;
}

int main(void) {
    g_log_sock = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&g_log_addr, 0, sizeof g_log_addr);
    g_log_addr.sin_family = AF_INET;
    g_log_addr.sin_port = htons(VR_LOG_PORT);
    g_log_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    L("VI-Patch radio service v1 starting (pid %d)", (int)getpid());

    usleep(500 * 1000);
    int (*ao_init)(void) = sprx_sym("libSceAudioOut.sprx", "sceAudioOutInit");
    ao_open = sprx_sym("libSceAudioOut.sprx", "sceAudioOutOpen");
    ao_output = sprx_sym("libSceAudioOut.sprx", "sceAudioOutOutput");
    ao_close = sprx_sym("libSceAudioOut.sprx", "sceAudioOutClose");
    if (!ao_open || !ao_output || !ao_close) { L("audio out symbols missing"); for (;;) sleep(3600); }
    if (ao_init) ao_init();                    // already done by ShellUI, harmless

    g_ring = calloc(RING_FRAMES * 2, sizeof(int16_t));

    int s = socket(AF_INET, SOCK_DGRAM, 0);
    int big = 4 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    struct sockaddr_in me;
    memset(&me, 0, sizeof me);
    me.sin_family = AF_INET;
    me.sin_port = htons(VR_PORT);
    me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // handover: ask an older copy to quit, then take the port; a QUIT carrying our own
    // birth time can arrive late over loopback and is ignored.
    g_born = (uint32_t)(mono_now() * 1000);
    {
        struct vr_hdr q = {{'V', 'R', 'A', 'D'}, 9, 0, 0, g_born};
        int t = socket(AF_INET, SOCK_DGRAM, 0);
        sendto(t, &q, sizeof q, 0, (struct sockaddr *)&me, sizeof me);
        close(t);
    }
    int b = -1;
    for (int tries = 0; tries < 20 && b != 0; tries++) {
        b = bind(s, (struct sockaddr *)&me, sizeof me);
        if (b != 0) usleep(250000);
    }
    L("bind %d -> %d", VR_PORT, b);
    struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    pthread_t th;
    pthread_create(&th, NULL, player, NULL);

    static uint8_t buf[65536];
    for (;;) {
        if (g_quit) {                          // never return from main inside ShellUI: idle forever
            pthread_join(th, NULL);
            L("handed over to a newer copy - idle");
            close(s);
            for (;;) sleep(3600);
        }
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n = recvfrom(s, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
        if (n < (ssize_t)sizeof(struct vr_hdr)) continue;
        struct vr_hdr *h = (struct vr_hdr *)buf;
        if (memcmp(h->magic, "VRAD", 4)) continue;
        switch (h->type) {
        case 1:  // BEGIN
            pthread_mutex_lock(&g_mx);
            if (!g_playing) g_rd = g_wr = 0;
            g_end = 0;
            g_paused = 0;
            g_playing = 1;
            pthread_mutex_unlock(&g_mx);
            L("BEGIN");
            break;
        case 2:  // PCM stereo
            ring_put((const int16_t *)(buf + sizeof *h), (int)((n - (ssize_t)sizeof *h) / 4));
            break;
        case 3:  // END
            g_end = 1;
            L("END (buffered %.2f s)", ring_count() / 48000.0);
            break;
        case 4: {  // PING
            char r[64];
            int m = snprintf(r, sizeof r, "PONG %u %d %d %u", ring_count(), g_playing ? (g_paused ? 2 : 1) : 0, g_volume, g_born);
            sendto(s, r, m, 0, (struct sockaddr *)&from, fl);
            break;
        }
        case 5:  // VOLUME
            if (n >= (ssize_t)sizeof *h + 4) {
                uint32_t v;
                memcpy(&v, buf + sizeof *h, 4);
                g_volume = v > 100 ? 100 : (int)v;
                L("volume %d", g_volume);
            }
            break;
        case 6: g_paused = 1; L("PAUSE"); break;
        case 7: g_paused = 0; L("RESUME"); break;
        case 8:  // FLUSH
            pthread_mutex_lock(&g_mx);
            g_rd = g_wr;
            pthread_mutex_unlock(&g_mx);
            L("FLUSH");
            break;
        case 9:  // QUIT
            if (h->seq == g_born) break;       // our own start-up QUIT, arrived late
            L("QUIT received");
            g_quit = 1;
            break;
        }
    }
    return 0;
}
