/* radiocustom: adds a "Custom" (VI-Patch Radio) entry to GTA VI's radio wheel, or undoes it.
 * Mode from /data/vi-patch/radio/custom.txt: "add" or "undo". Log: /data/vi-patch/radio/custom.log.
 * Recipe: RADIO.md "Radio wheel round 3". Radio object = [eboot + 0xDCEC6C0]: list of station pointers at +0x40,
 * count +0x840, wheel count +0x964 (the first N list entries are the wheel), current station +0xF68,
 * "list changed" +0x978.
 * add (T3): a copy of one idle wheel station reset to the constructor's fresh playback state (own empty stream
 * list: no objects shared with the template; T2 shared them and crashed), only the name hash changed, goes into
 * the free eboot bss page 0xE7C6000 (station 0x670 at +0, asset copy at +0x700), then:
 * list[count] = list[wheel]; count + 1; list[wheel] = clone; wheel + 1; changed = 1. Originals go to custom.bak.
 * Single thread; game memory only through kernel_proc_copyin / copyout. GTA VI PPSA38500 01.002.001. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <ps5/kernel.h>

#define DIR_     "/data/vi-patch/radio"
#define TITLE    "PPSA38500"
#define OBJ_RVA  0xDCEC6C0u
#define PAGE_RVA 0xE7C6000u      /* free bss page: clone station at +0, asset copy at +0x700 */
#define ST_SIZE  0x670u
#define AS_OFF   0x700u
#define AS_MAX   0x400u
#define O_LIST   0x40u
#define O_COUNT  0x840u
#define O_WHEEL  0x964u
#define O_CHANGE 0x978u
#define O_CUR    0xF68u
#define ST_ASSET 0x368u

typedef struct { char pad[45]; char msg[3075]; } notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);
int sceKernelGetAppInfo(pid_t pid, void *info);

static FILE *g_log;
static void lg(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    if (g_log) { vfprintf(g_log, fmt, ap); fputc('\n', g_log); fflush(g_log); }
    va_end(ap);
}
static void note(const char *m) {
    notify_t n; memset(&n, 0, sizeof n); snprintf(n.msg, sizeof n.msg, "\xF0\x9F\x93\xBB %s", m);
    sceKernelSendNotificationRequest(0, &n, sizeof n, 0); lg("NOTE %s", m);
}
static int title_of(pid_t pid, char out[16]) {
    uint8_t info[0x100]; size_t i, k; memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info)) return -1;
    for (i = 0; i + 9 <= sizeof info; i++) {
        for (k = 0; k < 9; k++) { uint8_t c = info[i + k]; if (k < 4 ? (c < 'A' || c > 'Z') : (c < '0' || c > '9')) break; }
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
    free(buf); return found;
}
static uint64_t eboot_base(pid_t pid) {
    uint32_t h; if (kernel_dynlib_handle(pid, "eboot.bin", &h)) return 0;
    intptr_t b = kernel_dynlib_mapbase_addr(pid, h); return b > 0 ? (uint64_t)b : 0;
}
static pid_t g_pid;
static int rd(uint64_t a, void *v, size_t n) { return kernel_proc_copyout(g_pid, (intptr_t)a, v, n); }
static int wr(uint64_t a, const void *v, size_t n) {
    static uint8_t chk[0x1000];
    if (kernel_proc_copyin(g_pid, (void *)v, (intptr_t)a, n)) return -1;
    if (n <= sizeof chk && (rd(a, chk, n) || memcmp(chk, v, n))) return -2;
    return 0;
}
static uint64_t rq(uint64_t a) { uint64_t v = 0; rd(a, &v, 8); return v; }
static uint32_t rdw(uint64_t a) { uint32_t v = 0; rd(a, &v, 4); return v; }
static uint32_t joaat(const char *s) {
    uint32_t h = 0;
    for (; *s; s++) { uint8_t c = (uint8_t)*s; if (c >= 'A' && c <= 'Z') c |= 0x20; h += c; h += h << 10; h ^= h >> 6; }
    h += h << 3; h ^= h >> 11; return h + (h << 15);
}
struct bak { uint64_t magic, obj, clone, l_wheel, l_count; uint32_t count, wheel; uint64_t tpl, tpl_asset; uint32_t alen, pad; };

static void watch(uint64_t obj, uint64_t clone, int secs) {
    uint64_t last = 0; uint32_t lw = 0;
    for (int t = 0; t < secs; t++) {
        uint64_t cur = rq(obj + O_CUR); uint32_t w = rdw(obj + O_WHEEL);
        if (cur != last || w != lw || t % 5 == 0)
            lg("watch %2d s: current %llx%s  wheel %u", t, (unsigned long long)cur, cur == clone ? " = CUSTOM" : "", w);
        if (cur == clone && last != clone) lg("NOTE Custom station selected");
        last = cur; lw = w; sleep(1);
    }
}

static int do_add(uint64_t base) {
    uint64_t obj = rq(base + OBJ_RVA);
    if (!obj) { lg("radio object pointer is 0 (radio not set up yet?)"); return -1; }
    uint32_t count = rdw(obj + O_COUNT), wheel = rdw(obj + O_WHEEL);
    uint64_t cur = rq(obj + O_CUR), clone = base + PAGE_RVA;
    lg("obj %llx count %u wheel %u current %llx clone VA %llx", (unsigned long long)obj, count, wheel,
       (unsigned long long)cur, (unsigned long long)clone);
    if (count < 141 || count > 255 || (wheel != 22 && wheel != 23)) { lg("unexpected count/wheel (expected 141..255 / 22 or 23): nothing written"); return -1; }
    static uint64_t list[256];
    if (rd(obj + O_LIST, list, 8 * (count + 1))) { lg("list read failed"); return -1; }
    int in_list = -1;
    for (uint32_t i = 0; i < count; i++) if (list[i] == clone) in_list = (int)i;
    if (in_list >= 0 && cur == clone) { lg("Custom is in the list (index %d) and playing: select another station, then send add again", in_list); lg("NOTE Custom: select another station first"); return -1; }
    if (in_list >= 0) lg("Custom already in the list (index %d): refreshing the clone in place", in_list);
    /* template: an idle wheel station (not the playing one, not index 0), self pointers checked */
    uint64_t tpl = 0; uint32_t ti = 0; static uint8_t st[ST_SIZE];
    for (uint32_t i = 1; i < wheel && !tpl; i++) {
        if (list[i] == cur || !list[i] || rd(list[i], st, ST_SIZE)) continue;
        uint64_t s0, s18, s198, s270;
        memcpy(&s0, st, 8); memcpy(&s18, st + 0x18, 8); memcpy(&s198, st + 0x198, 8); memcpy(&s270, st + 0x270, 8);
        if (s0 == list[i] && s18 == s0 + 0x20 && s198 == s0 + 0x1A0 && s270 == s0 + 0x278) { tpl = list[i]; ti = i; }
    }
    if (!tpl) { lg("no sane idle wheel station found: nothing written"); return -1; }
    uint64_t asset; memcpy(&asset, st + ST_ASSET, 8);
    static uint8_t as[AS_MAX];
    if (!asset || rd(asset, as, AS_MAX)) { lg("template asset %llx unreadable", (unsigned long long)asset); return -1; }
    uint32_t alen = AS_MAX;      /* asset records are packed: the next record starts with 10 xx a0 aa aa */
    for (uint32_t k = 12; k + 5 <= AS_MAX; k++)
        if (as[k] == 0x10 && as[k + 2] == 0xa0 && as[k + 3] == 0xaa && as[k + 4] == 0xaa) { alen = k; break; }
    uint32_t oldhash; memcpy(&oldhash, as + 8, 4);
    lg("template list[%u] %llx, asset %llx (%u bytes, name hash %08x)", ti, (unsigned long long)tpl,
       (unsigned long long)asset, alen, oldhash);
    /* build the clone in the bss page */
    uint64_t c0 = clone, c18 = clone + 0x20, c198 = clone + 0x1A0, c270 = clone + 0x278, ca = clone + AS_OFF;
    memcpy(st, &c0, 8); memcpy(st + 0x18, &c18, 8); memcpy(st + 0x198, &c198, 8); memcpy(st + 0x270, &c270, 8);
    memcpy(st + ST_ASSET, &ca, 8);
    /* T3: give the clone its OWN fresh playback state (constructor 0x44CE060 values). T2 crashed because the copied
       inline stream array (+0x20, count +0x14) pointed at the template's stream objects: two stations drove the same
       objects (abort int 0x41 at 0x3A4E36 from the stream update at 0x6DBF49). [seen] */
    {
        uint32_t z32 = 0, ten = 0xa; uint64_t z64 = 0, m1 = ~0ull, x7f = 0x7f, c178 = 0x3e800000000ull, ff = 0xffffffffull, c3a8 = 0xbff0000000000000ull;
        memcpy(st + 0x14, &z32, 4); memset(st + 0x20, 0, 0x100);                   /* stream array: empty, cap 0x20 kept */
        memcpy(st + 0x120, &ten, 4); memcpy(st + 0x124, &z64, 8); memcpy(st + 0x12c, &z32, 4);
        memset(st + 0x160, 0, 0x30); memcpy(st + 0x168, &m1, 8); memcpy(st + 0x170, &x7f, 8); memcpy(st + 0x178, &c178, 8);
        memcpy(st + 0x338, &ff, 8); memcpy(st + 0x340, &z32, 4); memcpy(st + 0x348, &x7f, 8); memcpy(st + 0x350, &x7f, 8);
        memset(st + 0x358, 0, 0x10); memset(st + 0x370, 0, 0x38); memcpy(st + 0x3a8, &c3a8, 8);
        memset(st + 0x3ef, 0, 0x612 - 0x3ef);
    }
    uint32_t h = joaat("VIP_RADIO_CUSTOM"); memcpy(as + 8, &h, 4);
    /* T4: no tracks. Asset +0x3C = track count, 12-byte entries {id, -1, 0} from +0x40, then a second list (u32 count +
       8-byte entries): with 0 tracks it starts at +0x40. Init (0x3974B7E) and update (0x6DCDB8) skip a 0 count; the
       picker (0x6D198A..0x6D19BB) reads [+0x40] = 0 -> [+0x44] = 0 -> skips. [seen] */
    if (alen > 0x48) { uint32_t z = 0; memcpy(as + 0x3c, &z, 4); memset(as + 0x40, 0, alen - 0x40); }
    /* T5: T4 still played: the 2nd music source is the ref block +0x14..+0x28 (6 refs, 0xFFFFFFFF end at +0x2C) with its
       count at +0x38 (stations 14/17/21/22 run with +0x38 = 0) [seen dump t4]. Count 0 -> no ref-built streams [guess]. */
    { uint32_t z = 0; memcpy(as + 0x38, &z, 4); }
    static uint8_t zero[0x1000 - AS_OFF];
    if (wr(clone + AS_OFF, zero, sizeof zero) || wr(clone + AS_OFF, as, alen) || wr(clone, st, ST_SIZE)) {
        lg("clone write to bss failed"); return -1;
    }
    lg("clone written: station %llx, asset %llx, name hash %08x (joaat vip_radio_custom)", (unsigned long long)clone,
       (unsigned long long)ca, h);
    if (in_list >= 0) { uint32_t one = 1; wr(obj + O_CHANGE, &one, 4); lg("NOTE Custom refreshed (open the wheel)"); watch(obj, clone, 60); return 0; }
    /* save originals, then the list writes in a safe order */
    struct bak b = { 0x56524143u, obj, clone, list[wheel], list[count], count, wheel, tpl, asset, alen, 0 };
    FILE *f = fopen(DIR_ "/custom.bak", "wb");
    if (!f || fwrite(&b, sizeof b, 1, f) != 1) { if (f) fclose(f); lg("cannot write custom.bak: list not changed"); return -1; }
    fclose(f);
    uint32_t c1 = count + 1, w1 = wheel + 1, one = 1;
    int r = wr(obj + O_LIST + 8ull * count, &list[wheel], 8);
    lg("list[%u] = list[%u] (%llx) rc %d", count, wheel, (unsigned long long)list[wheel], r);
    if (!r) { r = wr(obj + O_COUNT, &c1, 4); lg("count %u -> %u rc %d", count, c1, r); }
    if (!r) { r = wr(obj + O_LIST + 8ull * wheel, &clone, 8); lg("list[%u] = Custom rc %d", wheel, r); }
    if (!r) { r = wr(obj + O_WHEEL, &w1, 4); lg("wheel %u -> %u rc %d", wheel, w1, r); }
    if (!r) { r = wr(obj + O_CHANGE, &one, 4); lg("list changed flag set rc %d", r); }
    if (r) { lg("NOTE Custom: a list write failed (see custom.log); send again with undo"); return -1; }
    lg("Custom station added (wheel 23)"); note("Custom radio ready");
    watch(obj, clone, 60);
    return 0;
}
static int do_undo(uint64_t base) {
    struct bak b; FILE *f = fopen(DIR_ "/custom.bak", "rb");
    memset(&b, 0, sizeof b);
    size_t nb = f ? fread(&b, 1, sizeof b, f) : 0;     /* older builds wrote 48 bytes (no template fields): accepted */
    if (!f || nb < 48 || b.magic != 0x56524143u) { if (f) fclose(f); lg("no valid custom.bak (%zu bytes): nothing to undo", nb); return -1; }
    fclose(f);
    uint64_t obj = rq(base + OBJ_RVA);
    if (obj != b.obj) {
        lg("radio object changed (%llx, backup %llx): game restarted, nothing to undo", (unsigned long long)obj, (unsigned long long)b.obj);
        remove(DIR_ "/custom.bak"); return 0;
    }
    uint32_t one = 1; int r = 0, k;
    k = wr(obj + O_WHEEL, &b.wheel, 4); lg("wheel -> %u rc %d", b.wheel, k); r |= k;
    k = wr(obj + O_LIST + 8ull * b.wheel, &b.l_wheel, 8); lg("list[%u] -> %llx rc %d", b.wheel, (unsigned long long)b.l_wheel, k); r |= k;
    k = wr(obj + O_COUNT, &b.count, 4); lg("count -> %u rc %d", b.count, k); r |= k;
    k = wr(obj + O_LIST + 8ull * b.count, &b.l_count, 8); lg("list[%u] -> %llx rc %d", b.count, (unsigned long long)b.l_count, k); r |= k;
    wr(obj + O_CHANGE, &one, 4);
    note(r ? "Custom undo: a write failed (see custom.log)" : "Custom station removed");
    if (!r) remove(DIR_ "/custom.bak");
    return r;
}
static int load_bak(struct bak *b) {
    memset(b, 0, sizeof *b);
    FILE *f = fopen(DIR_ "/custom.bak", "rb"); int ok = f && fread(b, 1, sizeof *b, f) >= 48 && b->magic == 0x56524143u;
    if (f) fclose(f);
    return ok ? 0 : -1;
}
/* dump: clone page (station + asset copy), the template asset and, per wheel slot, the list pointer + asset pointer +
   the first 0x78 asset bytes -> custom_dump.bin. Compare per-station fields to find the wheel label field. */
static int do_dump(uint64_t base) {
    struct bak b; uint64_t obj = rq(base + OBJ_RVA); static uint8_t buf[0x1000]; static uint64_t list[64];
    if (!obj) { lg("dump: no radio object"); return -1; }
    uint32_t wheel = rdw(obj + O_WHEEL), n = 0;
    if (wheel > 64) wheel = 64;
    rd(obj + O_LIST, list, 8 * wheel);
    FILE *f = fopen(DIR_ "/custom_dump.bin", "wb");
    if (!f) return -1;
    uint64_t clone = base + PAGE_RVA;
    memset(buf, 0, sizeof buf); rd(clone, buf, 0x1000); fwrite(buf, 1, 0x1000, f);            /* 0x0000 */
    memset(buf, 0, 0x400); if (!load_bak(&b) && b.tpl_asset) rd(b.tpl_asset, buf, 0x400);
    fwrite(buf, 1, 0x400, f);                                                                    /* 0x1000 */
    for (uint32_t i = 0; i < wheel; i++) {                                                       /* 0x1400 + i*0x88 */
        uint64_t a = list[i] ? rq(list[i] + ST_ASSET) : 0;
        memset(buf, 0, 0x88); memcpy(buf, &list[i], 8); memcpy(buf + 8, &a, 8);
        if (a) rd(a, buf + 0x10, 0x78);
        fwrite(buf, 1, 0x88, f); n++;
    }
    fclose(f);
    lg("dump: obj %llx wheel %u current %llx clone %llx; layout: clone page 0x1000, template asset 0x400, then 0x88 per wheel slot (%u)",
       (unsigned long long)obj, wheel, (unsigned long long)rq(obj + O_CUR), (unsigned long long)clone, n);
    note("Custom: dump written (custom_dump.bin)");
    return 0;
}
/* label OFF IDX: copy the u32 at asset+OFF of wheel station IDX into the clone's asset copy. If the wheel then shows
   station IDX's name for Custom, OFF is the label field. The old value is logged. */
static int do_label(uint64_t base, uint32_t off, uint32_t idx) {
    uint64_t obj = rq(base + OBJ_RVA), clone = base + PAGE_RVA;
    if (!obj || off >= 0x3c || (off & 3) || idx > 40) { lg("label: bad args (hex offset < 0x3c, multiple of 4; wheel index)"); return -1; }
    uint64_t src = rq(obj + O_LIST + 8ull * idx), sa = src ? rq(src + ST_ASSET) : 0;
    uint32_t v = 0, old = rdw(clone + AS_OFF + off), one = 1;
    if (!sa || rd(sa + off, &v, 4)) { lg("label: source station %u unreadable", idx); return -1; }
    int r = wr(clone + AS_OFF + off, &v, 4);
    wr(obj + O_CHANGE, &one, 4);
    lg("label: clone asset +0x%x %08x -> %08x (from wheel station %u, asset %llx) rc %d", off, old, v, idx, (unsigned long long)sa, r);
    char m[96]; snprintf(m, sizeof m, "Custom: asset +0x%x <- station %u (reopen the wheel)", off, idx);
    note(m);
    return r;
}
/* ---- Custom = Radio Off + our player (2026-12-01, RADIO.md "Custom = Radio Off + our player") ----
 * The current station F68 comes from the player's vehicle radio emitter (getter 0x2C83F0): hash map at obj+0xFA8
 * (bucket count) / obj+0xFB0 (buckets of 0x110: 16 control bytes + 16 {key, emitter}), key = [[[0xDCDBCB0]+0x20]+0x60].
 * Emitter: +0x1C0 station, +0x1D0 next station, +0x200 on/off request (1 on, 2 off; the radio update at 0xE4339E
 * copies it to +0x3D7), +0x3D7 radio on. "emit" logs these (read only). "auto" asks the game to switch the radio off
 * when the emitter tunes to Custom (one word written by a cave on the game thread: offcave.asm) and sends resume /
 * pause to vi-radio (UDP 127.0.0.1:9112). */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include "offcave.h"
#define G_VEH    0xDCDBCB0u
#define O_MAPN   0xFA8u
#define O_MAPB   0xFB0u
#define E_ST     0x1C0u
#define E_NEXT   0x1D0u
#define E_REQ    0x200u
#define E_ON     0x3D7u
#define SITE     0x840F896u
#define CAVE     0x8F6B700u
#define REQP     0xE7C6F00u
#define REQV     0xE7C6F08u
#define DONE_    0xE7C6F0Cu
#define CNT_     0xE7C6F10u
static const uint8_t SITE_ORIG[7] = { 0x48, 0x8b, 0x3d, 0xb3, 0x54, 0xc5, 0x05 };
static uint64_t g_dmap, g_cr3;
static uint64_t proc_cr3(pid_t pid) {
    intptr_t proc = kernel_get_proc(pid); if (!proc || !KERNEL_OFFSET_VMSPACE_VM_PMAP) return 0;
    uint64_t vms = (uint64_t)kernel_getlong(proc + KERNEL_OFFSET_PROC_P_VMSPACE), d[2];
    if (!vms || kernel_copyout((intptr_t)(vms + KERNEL_OFFSET_VMSPACE_VM_PMAP + 32), d, sizeof d)) return 0;
    g_dmap = d[0] - d[1]; return d[1];
}
static uint64_t v2p(uint64_t va, uint64_t *lim) {
    uint64_t e = g_cr3 & 0x000ffffffffff000ull;
    for (int sh = 39; sh >= 12; sh -= 9) {
        e = (uint64_t)kernel_getlong((intptr_t)(g_dmap + e + ((va >> sh) & 0x1ff) * 8));
        if (!(e & 1)) return (uint64_t)-1;
        if ((e & 0x80) || sh == 12) {
            e &= (1ull << 52) - (1ull << sh); e |= va & ((1ull << sh) - 1);
            if (lim) *lim = (e | ((1ull << sh) - 1)) + 1; return e;
        }
        e &= 0x000ffffffffff000ull;
    }
    return (uint64_t)-1;
}
/* physical read/write, only used for eboot text (cave, site) and eboot bss words */
static int prw(uint64_t va, void *buf, size_t len, int w) {
    uint8_t *p = buf;
    while (len) {
        uint64_t lim = 0, pa = v2p(va, &lim); if (pa == (uint64_t)-1) return -1;
        size_t c = (size_t)(lim - pa); if (c > len) c = len; if (!c || lim <= pa) return -1;
        if (w ? kernel_copyin(p, (intptr_t)(g_dmap + pa), c) : kernel_copyout((intptr_t)(g_dmap + pa), p, c)) return -1;
        va += c; p += c; len -= c;
    }
    return 0;
}
static int hexb(const char *h, uint8_t *o, int max) {
    int n = 0; for (; h[0] && h[1] && n < max; h += 2) { unsigned v; sscanf(h, "%2x", &v); o[n++] = (uint8_t)v; } return n;
}
static uint64_t find_emitter(uint64_t base, uint64_t obj) {
    uint64_t g = rq(base + G_VEH), v = g ? rq(g + 0x20) : 0, key = v ? rq(v + 0x60) : 0;
    uint32_t n = rdw(obj + O_MAPN); uint64_t tb = rq(obj + O_MAPB);
    if (!n || !tb || (n & (n - 1)) || n > 4096) return 0;
    uint32_t h = (uint32_t)key, mask = n - 1, b = (h >> 7) & mask; uint8_t want = h & 0x7f;
    static uint8_t bk[0x110];
    for (uint32_t step = 0; step < n; step++, b = (b + 1) & mask) {
        if (rd(tb + (uint64_t)b * 0x110, bk, sizeof bk)) return 0;
        int empty = 0;
        for (int s = 0; s < 16; s++) {
            if (bk[s] & 0x80) empty = 1;
            if (bk[s] != want) continue;
            uint64_t k, e; memcpy(&k, bk + 0x10 + s * 16, 8); memcpy(&e, bk + 0x18 + s * 16, 8);
            if (k == key) return e;
        }
        if (empty) return 0;
    }
    return 0;
}
static int g_udp = -1;
static void radio_cmd(const char *c) {
    if (g_udp < 0) g_udp = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to; memset(&to, 0, sizeof to); to.sin_family = AF_INET; to.sin_port = htons(9112);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(g_udp, c, strlen(c), 0, (struct sockaddr *)&to, sizeof to); lg("vi-radio <- %s", c);
}
static void emit_log(int t, uint64_t obj, uint64_t em, uint64_t clone) {
    uint64_t st = em ? rq(em + E_ST) : 0, nx = em ? rq(em + E_NEXT) : 0; uint32_t rq_ = em ? rdw(em + E_REQ) : 0;
    uint8_t on = 0; if (em) rd(em + E_ON, &on, 1);
    lg("t %3d: F68 %llx | emitter %llx st %llx%s next %llx req %u on %u | obj+0x970 %u", t,
       (unsigned long long)rq(obj + O_CUR), (unsigned long long)em, (unsigned long long)st, st == clone ? "=CUSTOM" : "",
       (unsigned long long)nx, rq_, on, rdw(obj + 0x970));
}
static int do_emit(uint64_t base, int secs) {
    uint64_t obj = rq(base + OBJ_RVA), clone = base + PAGE_RVA; if (!obj) { lg("no radio object"); return -1; }
    for (int t = 0; t < secs * 2; t++) { emit_log(t / 2, obj, find_emitter(base, obj), clone); usleep(500000); }
    return 0;
}
/* scan every map entry: log them once (dump=1), return the emitter whose station (+0x1C0) == want and on (+0x3D7) */
static uint64_t scan_emitters(uint64_t obj, uint64_t want, int dump) {
    uint32_t n = rdw(obj + O_MAPN); uint64_t tb = rq(obj + O_MAPB), hit = 0, any = 0;
    if (!n || !tb || n > 4096) { if (dump) lg("map: n %u tb %llx (bad)", n, (unsigned long long)tb); return 0; }
    static uint8_t bk[0x110];
    for (uint32_t b = 0; b < n; b++) {
        if (rd(tb + (uint64_t)b * 0x110, bk, sizeof bk)) break;
        for (int s = 0; s < 16; s++) {
            if (bk[s] & 0x80) continue;
            uint64_t k, e; memcpy(&k, bk + 0x10 + s * 16, 8); memcpy(&e, bk + 0x18 + s * 16, 8);
            if (!e) continue;
            uint64_t st = rq(e + E_ST); uint8_t on = 0; rd(e + E_ON, &on, 1);
            if (dump) lg("map b%u s%d: key %llx emitter %llx st %llx on %u req %u", b, s, (unsigned long long)k,
                         (unsigned long long)e, (unsigned long long)st, on, rdw(e + E_REQ));
            if (st == want && want) { if (on) hit = e; else if (!any) any = e; }
        }
    }
    return hit ? hit : any;
}
static void unsite(uint64_t base) { prw(base + SITE, (void *)SITE_ORIG, 7, 1); lg("site restored"); }
static int do_auto(uint64_t base, int secs) {
    uint64_t obj = rq(base + OBJ_RVA), clone = base + PAGE_RVA; if (!obj) { lg("no radio object"); return -1; }
    if (!(g_cr3 = proc_cr3(g_pid))) { lg("no page table"); return -1; }
    uint8_t site[7], cave[sizeof OFF_CAVE / 2], cur[sizeof cave]; int cn = hexb(OFF_CAVE, cave, sizeof cave);
    if (prw(base + SITE, site, 7, 0) || memcmp(site, SITE_ORIG, 7)) { lg("site 0x%x not original (%02x %02x): another tool uses it, stop", SITE, site[0], site[1]); return -1; }
    if (prw(base + CAVE, cur, cn, 0)) { lg("cave read failed"); return -1; }
    for (int i = 0; i < cn; i++) if (cur[i] && cur[i] != cave[i]) { lg("cave 0x%x not free (byte %d = %02x), stop", CAVE, i, cur[i]); return -1; }
    uint8_t words[0x14]; if (prw(base + REQP, words, sizeof words, 0)) { lg("bss words not readable, stop"); return -1; }
    memset(words, 0, sizeof words); prw(base + REQP, words, sizeof words, 1);
    prw(base + CAVE, cave, cn, 1);
    int32_t rel = (int32_t)(CAVE - (SITE + 5)); uint8_t jmp[7] = { 0xe9, 0, 0, 0, 0, 0x90, 0x90 }; memcpy(jmp + 1, &rel, 4);
    prw(base + SITE, jmp, 7, 1);
    usleep(500000); uint32_t cnt = 0; prw(base + CNT_, &cnt, 4, 0);
    lg("auto: cave in, %u frames in 0.5 s", cnt);
    if (!cnt) { lg("cave not running (paused / menu?)"); unsite(base); return -1; }
    { uint64_t g = rq(base + G_VEH), v = g ? rq(g + 0x20) : 0;
      lg("lookup key used before: %llx (g %llx veh %llx)", (unsigned long long)(v ? rq(v + 0x60) : 0), (unsigned long long)g, (unsigned long long)v); }
    scan_emitters(obj, 0, 1);
    int active = 0, t = 0, dumped = 0; uint64_t act_em = 0;
    for (int64_t ticks = 0; ticks < (int64_t)secs * 4; ticks++) {
        uint64_t f68 = rq(obj + O_CUR);
        if (ticks % 4 == 0) lg("t %3d: F68 %llx%s active %d em %llx", t++, (unsigned long long)f68, f68 == clone ? "=CUSTOM" : "", active, (unsigned long long)act_em);
        if (!active && f68 == clone) {
            uint64_t em = scan_emitters(obj, clone, !dumped); dumped = 1;
            if (em) {
                uint32_t v = 2; uint64_t p = em; uint8_t on = 0; rd(em + E_ON, &on, 1);
                prw(base + REQV, &v, 4, 1); prw(base + REQP, &p, 8, 1);
                radio_cmd("resume"); note("Custom: your radio"); active = 1; act_em = em;
                lg("Custom picked: emitter %llx (on %u) radio off requested, vi-radio resumed", (unsigned long long)em, on);
            } else if (ticks % 4 == 0) lg("Custom picked but no map entry has station = Custom");
        } else if (active) {
            uint64_t st = rq(act_em + E_ST); uint8_t on = 0; rd(act_em + E_ON, &on, 1);
            if (on && st == clone) {
                uint32_t v = 2; uint64_t p = act_em; prw(base + REQV, &v, 4, 1); prw(base + REQP, &p, 8, 1);
                lg("Custom on again: radio off requested again");
            } else if (on && st != clone) {
                radio_cmd("pause"); active = 0; lg("another station (st %llx on %u F68 %llx): vi-radio paused", (unsigned long long)st, on, (unsigned long long)f68); act_em = 0;
            }
        }
        usleep(250000);
    }
    uint32_t done = 0; prw(base + DONE_, &done, 4, 0); lg("auto end: %u off requests written by the cave", done);
    unsite(base);
    return 0;
}

/* ---- find (read only): which heap fields hold the Custom pointer while Custom plays, and which of them then
 * follow a normal station. Scans the rw VM map entries inside 0x1000000000..0x1200000000 in 64 KB chunks with
 * kernel_proc_copyout (unreadable chunks are skipped). Hits: custom.log + find_hits.txt. */
#include <stddef.h>
#define FIND_LO 0x1000000000ull
#define FIND_HI 0x1200000000ull
#define FIND_MAX 400
static uint64_t g_authid; static uint8_t g_caps[16];
static int raise_cred(void) {
    uint8_t all[16]; memset(all, 0xff, sizeof all); pid_t me = getpid();
    if (!(g_authid = kernel_get_ucred_authid(me)) || kernel_get_ucred_caps(me, g_caps)) return -1;
    if (kernel_set_ucred_authid(me, 0x4800000000010003l)) return -1;
    if (kernel_set_ucred_caps(me, all)) { kernel_set_ucred_authid(me, g_authid); return -1; }
    return 0;
}
static void drop_cred(void) { pid_t me = getpid(); kernel_set_ucred_authid(me, g_authid); kernel_set_ucred_caps(me, g_caps); }
static int wait_f68(uint64_t obj, uint64_t clone, int want_custom, int secs) {
    for (int t = 0; t < secs * 4; t++) {
        uint64_t f = rq(obj + O_CUR);
        if (want_custom ? f == clone : (f && f != clone)) return 1;
        usleep(250000);
    }
    return 0;
}
static int do_find(uint64_t base) {
    uint64_t obj = rq(base + OBJ_RVA), clone = base + PAGE_RVA; if (!obj) { lg("no radio object"); return -1; }
    lg("find: clone %llx; waiting up to 120 s for Custom to be selected (F68 == clone)", (unsigned long long)clone);
    note("Custom find: select Custom in the wheel");
    if (!wait_f68(obj, clone, 1, 120)) { lg("Custom was not selected: stop"); return -1; }
    sleep(2);
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, (int)g_pid }; size_t sz = 0; uint8_t *mb;
    int raised = !raise_cred();
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !sz) { lg("vmmap size failed"); if (raised) drop_cred(); return -1; }
    sz = sz * 4 / 3 + 4096;
    if (!(mb = malloc(sz)) || sysctl(mib, 4, mb, &sz, NULL, 0)) { lg("vmmap read failed"); free(mb); if (raised) drop_cred(); return -1; }
    if (raised) drop_cred();
    static uint64_t hits[FIND_MAX]; int nh = 0; uint64_t scanned = 0, skipped = 0;
    static uint8_t buf[0x10000];
    note("Custom find: scanning (keep Custom on)");
    for (uint8_t *p = mb; p + 32 <= mb + sz && nh < FIND_MAX;) {
        struct kinfo_vmentry *e = (struct kinfo_vmentry *)p;
        if (e->kve_structsize <= 0 || p + e->kve_structsize > mb + sz) break;
        p += e->kve_structsize;
        uint64_t s = e->kve_start, en = e->kve_end;
        if ((e->kve_protection & 3) != 3 || en <= FIND_LO || s >= FIND_HI) continue;
        if (s < FIND_LO) s = FIND_LO; if (en > FIND_HI) en = FIND_HI;
        for (uint64_t a = s; a < en && nh < FIND_MAX; a += sizeof buf) {
            size_t n = en - a < sizeof buf ? (size_t)(en - a) : sizeof buf;
            if (rd(a, buf, n)) { skipped += n; continue; }
            scanned += n;
            for (size_t i = 0; i + 8 <= n; i += 8) {
                uint64_t v; memcpy(&v, buf + i, 8);
                if (v == clone && nh < FIND_MAX) hits[nh++] = a + i;
            }
        }
    }
    free(mb);
    lg("find: scanned %llu MB, skipped %llu MB, %d hits of the Custom pointer", (unsigned long long)(scanned >> 20), (unsigned long long)(skipped >> 20), nh);
    FILE *hf = fopen(DIR_ "/find_hits.txt", "w");
    for (int i = 0; i < nh; i++) {
        uint8_t ctx[0x40]; char hx[0x81]; memset(ctx, 0, sizeof ctx); rd(hits[i] - 0x20, ctx, sizeof ctx);
        for (int k = 0; k < 0x40; k++) sprintf(hx + k * 2, "%02x", ctx[k]);
        lg("hit %3d %llx%s: [-0x20..+0x20] %s", i, (unsigned long long)hits[i], hits[i] == obj + O_CUR ? " (obj+F68)" :
           (hits[i] >= obj + O_LIST && hits[i] < obj + O_COUNT) ? " (station list)" : "", hx);
        if (hf) fprintf(hf, "%llx\n", (unsigned long long)hits[i]);
    }
    if (hf) fclose(hf);
    lg("find: now waiting up to 120 s for a NORMAL station (F68 != clone)");
    note("Custom find: now pick a normal station");
    if (!wait_f68(obj, clone, 0, 120)) { lg("no normal station picked: stop"); return 0; }
    sleep(2);
    uint64_t st = rq(obj + O_CUR); int follow = 0;
    lg("find: station now %llx; re-reading the hits", (unsigned long long)st);
    for (int i = 0; i < nh; i++) {
        uint64_t v = rq(hits[i]);
        if (v != clone) lg("hit %3d %llx now %llx%s", i, (unsigned long long)hits[i], (unsigned long long)v, v == st ? "  = NEW STATION (tracks the playing station)" : "");
        if (v == st) follow++;
    }
    lg("find done: %d hits follow the station, others still Custom or changed as listed", follow);
    note("Custom find: done");
    return 0;
}

/* ---- mem (read only): "mem <secs> <hex addr> ..." (up to 6): every second logs F68 and 0x80 bytes at each address
 * when they changed (first sample always), to compare Custom / Radio Off / a station. */
static int do_mem(uint64_t base, const char *line) {
    uint64_t obj = rq(base + OBJ_RVA), clone = base + PAGE_RVA, ad[6]; unsigned secs = 60; int na = 0;
    char w[7][24]; int n = sscanf(line, "%*s %u %23s %23s %23s %23s %23s %23s", &secs, w[0], w[1], w[2], w[3], w[4], w[5]);
    for (int i = 0; i + 1 < n && na < 6; i++) ad[na++] = strtoull(w[i], NULL, 16);
    if (!na || !obj) { lg("mem: need addresses / radio object"); return -1; }
    static uint8_t last[6][0x80]; int first = 1; uint64_t lf = 1;
    note("Custom mem: logging, switch Custom / Radio Off / a station");
    for (unsigned t = 0; t < secs; t++) {
        uint64_t f = rq(obj + O_CUR);
        if (f != lf || t % 5 == 0) lg("t %3u: F68 %llx%s", t, (unsigned long long)f, f == clone ? " = CUSTOM" : ""); lf = f;
        for (int i = 0; i < na; i++) {
            uint8_t b[0x80]; if (rd(ad[i], b, sizeof b)) { if (first) lg("  %llx unreadable", (unsigned long long)ad[i]); continue; }
            if (!first && !memcmp(b, last[i], sizeof b)) continue;
            memcpy(last[i], b, sizeof b);
            for (int r = 0; r < 0x80; r += 0x20) {
                char hx[0x41]; for (int k = 0; k < 0x20; k++) sprintf(hx + k * 2, "%02x", b[r + k]);
                lg("  t %3u %llx+%02x: %s", t, (unsigned long long)ad[i], r, hx);
            }
        }
        first = 0; sleep(1);
    }
    note("Custom mem: done");
    return 0;
}

/* ---- silent (auto v3): skip the per-station update (0x6D8E80) for the Custom clone (skipcave.asm, site 0x669FC2A),
 * so Custom builds / feeds no streams; vi-radio resumes while F68 == Custom and pauses otherwise. */
#include "skipcave.h"
#define S_SITE  0x669FC2Au
#define S_CAVE  0x8F6B780u
#define S_ON    0xE7C6F20u
#define S_HITS  0xE7C6F24u
static const uint8_t S_ORIG[8] = { 0x4c, 0x89, 0xff, 0xe8, 0x4e, 0x92, 0x03, 0xfa };
static int do_silent(uint64_t base, int secs) {
    uint64_t obj = rq(base + OBJ_RVA), clone = base + PAGE_RVA; if (!obj) { lg("no radio object"); return -1; }
    if (!(g_cr3 = proc_cr3(g_pid))) { lg("no page table"); return -1; }
    uint8_t site[8], cave[sizeof SKIP_CAVE / 2], cur[sizeof cave]; int cn = hexb(SKIP_CAVE, cave, sizeof cave);
    if (prw(base + S_SITE, site, 8, 0)) { lg("site read failed"); return -1; }
    int ours = site[0] == 0xe9;
    if (!ours && memcmp(site, S_ORIG, 8)) { lg("site 0x%x not original (%02x %02x): stop", S_SITE, site[0], site[1]); return -1; }
    if (prw(base + S_CAVE, cur, cn, 0)) { lg("cave read failed"); return -1; }
    for (int i = 0; i < cn; i++) if (cur[i] && cur[i] != cave[i]) { lg("cave 0x%x not free (byte %d = %02x), stop", S_CAVE, i, cur[i]); return -1; }
    uint32_t z[2] = { 0, 0 }; if (prw(base + S_ON, z, 8, 1)) { lg("bss words not writable, stop"); return -1; }
    prw(base + S_CAVE, cave, cn, 1);
    if (!ours) { int32_t rel = (int32_t)(S_CAVE - (S_SITE + 5)); uint8_t j[8] = { 0xe9, 0, 0, 0, 0, 0x90, 0x90, 0x90 };
                 memcpy(j + 1, &rel, 4); prw(base + S_SITE, j, 8, 1); }
    uint32_t on = 1; prw(base + S_ON, &on, 4, 1);
    lg("silent: cave in (site %s), Custom update skipped while ON", ours ? "already ours" : "patched");
    note("Custom: pick Custom for your music");
    int active = -1; uint32_t lh = 0;
    for (int t = 0; t < secs * 4; t++) {
        uint64_t f = rq(obj + O_CUR); int c = f == clone;
        if (c != active) { radio_cmd(c ? "resume" : "pause"); lg("F68 %llx -> %s", (unsigned long long)f, c ? "CUSTOM: vi-radio resume" : "station: vi-radio pause"); active = c; }
        if (t % 20 == 0) { uint32_t h = 0; prw(base + S_HITS, &h, 4, 0); lg("t %3d s: skipped updates %u (+%u)", t / 4, h, h - lh); lh = h; }
        usleep(250000);
    }
    on = 0; prw(base + S_ON, &on, 4, 1); usleep(200000);
    prw(base + S_SITE, (void *)S_ORIG, 8, 1); lg("silent end: ON 0, site restored");
    if (active == 1) radio_cmd("pause");
    return 0;
}

/* ---- label2 <key | hex hash>: sets the clone asset name hash (+0x8). T2 showed the wheel label disappears when this
 * hash changes, so the label key comes from it. "label2 VIP_TAB" (names hook text "VI-PATCH") proves whether the wheel
 * label goes through the names hook; "label2 VIP_RADIO_CUSTOM" = "Custom"; "label2 tpl" = the template's hash back. */
static int do_label2(uint64_t base, const char *line) {
    uint64_t obj = rq(base + OBJ_RVA), clone = base + PAGE_RVA; char arg[64] = ""; uint32_t h, old, one = 1;
    if (!obj || sscanf(line, "%*s %63s", arg) != 1) { lg("label2: need a key name, a hex hash or tpl"); return -1; }
    if (!strcmp(arg, "tpl")) h = 0xf2082835u;
    else if (!strncmp(arg, "0x", 2)) h = (uint32_t)strtoul(arg, NULL, 16);
    else h = joaat(arg);
    old = rdw(clone + AS_OFF + 8);
    int r = wr(clone + AS_OFF + 8, &h, 4);
    wr(obj + O_CHANGE, &one, 4);
    lg("label2: clone asset +0x8 %08x -> %08x (%s) rc %d", old, h, arg, r);
    char m[96]; snprintf(m, sizeof m, "Custom label key %s (%08x): reopen the wheel", arg, h); note(m);
    return r;
}

/* ---- strfind <text> (read only): finds the text as UTF-8 and UTF-16LE in the readable VM map entries inside the
 * eboot image and 0x1000000000..0x1200000000, logs each hit + 0x40 bytes, then finds 8-byte pointers to the hits
 * (one level up) and logs them + 0x40 bytes (text table entries; look for the station's name hash next to them). */
#define SF_MAX 48
static void hexdump_at(const char *tag, uint64_t a) {
    uint8_t b[0x40]; char hx[0x81]; memset(b, 0, sizeof b); rd(a - 0x20, b, sizeof b);
    for (int k = 0; k < 0x40; k++) sprintf(hx + k * 2, "%02x", b[k]);
    lg("%s %llx: [-0x20..+0x20] %s", tag, (unsigned long long)a, hx);
}
struct rng { uint64_t s, e; };
static int sf_ranges(uint64_t base, struct rng *r, int max) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, (int)g_pid }; size_t sz = 0; uint8_t *mb; int n = 0;
    int raised = !raise_cred();
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !sz) { if (raised) drop_cred(); return 0; }
    sz = sz * 4 / 3 + 4096;
    if (!(mb = malloc(sz)) || sysctl(mib, 4, mb, &sz, NULL, 0)) { free(mb); if (raised) drop_cred(); return 0; }
    if (raised) drop_cred();
    for (uint8_t *p = mb; p + 32 <= mb + sz && n < max;) {
        struct kinfo_vmentry *e = (struct kinfo_vmentry *)p;
        if (e->kve_structsize <= 0 || p + e->kve_structsize > mb + sz) break;
        p += e->kve_structsize;
        if (!(e->kve_protection & 1) || (e->kve_protection & 4)) continue;   /* readable, not code */
        uint64_t s = e->kve_start, en = e->kve_end;
        int img = s >= base && en <= base + 0x10000000ull, heap = en > FIND_LO && s < FIND_HI;
        if (!img && !heap) continue;
        if (heap) { if (s < FIND_LO) s = FIND_LO; if (en > FIND_HI) en = FIND_HI; }
        r[n].s = s; r[n].e = en; n++;
    }
    free(mb); return n;
}
static int do_strfind(uint64_t base, const char *line) {
    const char *t = line + 7; while (*t == ' ') t++;
    char txt[96]; snprintf(txt, sizeof txt, "%s", t); size_t tl = strlen(txt);
    while (tl && (txt[tl - 1] == '\n' || txt[tl - 1] == '\r')) txt[--tl] = 0;
    if (tl < 3) { lg("strfind: text too short"); return -1; }
    uint8_t u16[192]; for (size_t i = 0; i < tl; i++) { u16[i * 2] = (uint8_t)txt[i]; u16[i * 2 + 1] = 0; }
    static struct rng r[2048]; int nr = sf_ranges(base, r, 2048);
    lg("strfind '%s': %d ranges", txt, nr); if (!nr) return -1;
    static uint64_t hit[SF_MAX]; int nh = 0; static uint8_t buf[0x10000 + 256]; uint64_t mb = 0;
    for (int k = 0; k < nr && nh < SF_MAX; k++)
        for (uint64_t a = r[k].s; a < r[k].e && nh < SF_MAX; a += 0x10000) {
            size_t n = r[k].e - a < 0x10000 + 2 * tl ? (size_t)(r[k].e - a) : 0x10000 + 2 * tl;
            if (rd(a, buf, n)) continue; mb += n;
            size_t lim = n < 0x10000 ? n : 0x10000;
            for (size_t i = 0; i < lim && nh < SF_MAX; i++) {
                if (i + tl <= n && !memcmp(buf + i, txt, tl)) { hit[nh++] = a + i; hexdump_at("utf8 ", a + i); }
                else if (i + 2 * tl <= n && !memcmp(buf + i, u16, 2 * tl)) { hit[nh++] = a + i; hexdump_at("utf16", a + i); }
            }
        }
    lg("strfind: %d hits (%llu MB read); now pointers to them", nh, (unsigned long long)(mb >> 20));
    int np = 0;
    for (int k = 0; k < nr && nh && np < 200; k++)
        for (uint64_t a = r[k].s; a < r[k].e && np < 200; a += 0x10000) {
            size_t n = r[k].e - a < 0x10000 ? (size_t)(r[k].e - a) : 0x10000;
            if (rd(a, buf, n)) continue;
            for (size_t i = 0; i + 8 <= n; i += 8) {
                uint64_t v; memcpy(&v, buf + i, 8);
                for (int h = 0; h < nh; h++) if (v == hit[h]) {
                    char tg[32]; snprintf(tg, sizeof tg, "ptr->hit%d", h); hexdump_at(tg, a + i); np++; break; }
            }
        }
    lg("strfind done: %d pointers", np); note("Custom strfind: done");
    return 0;
}

/* ---- dumpx <hex addr> <hex len> (read only): saves len bytes (max 0x40000) to dumpx.bin and logs every list
 * station's index, pointer, asset and asset +0x8 name hash (wheel = first obj+0x964 entries). */
static int do_dumpx(uint64_t base, const char *line) {
    char a1s[32] = "", l1s[32] = ""; sscanf(line, "%*s %31s %31s", a1s, l1s);
    uint64_t a = strtoull(a1s, NULL, 16), len = strtoull(l1s, NULL, 16);
    if (!a || !len || len > 0x40000) { lg("dumpx: need <hex addr> <hex len <= 40000>"); return -1; }
    uint8_t *b = calloc(1, len); uint64_t bad = 0;
    for (uint64_t o = 0; o < len; o += 0x1000) { uint64_t n = len - o < 0x1000 ? len - o : 0x1000; if (rd(a + o, b + o, n)) bad += n; }
    FILE *f = fopen(DIR_ "/dumpx.bin", "wb"); if (f) { fwrite(b, 1, len, f); fclose(f); } free(b);
    lg("dumpx %llx len %llx -> dumpx.bin (%llu bytes unreadable, zero)", (unsigned long long)a, (unsigned long long)len, (unsigned long long)bad);
    uint64_t obj = rq(base + OBJ_RVA); uint32_t cnt = obj ? rdw(obj + O_COUNT) : 0, wh = obj ? rdw(obj + O_WHEEL) : 0;
    if (cnt > 256) cnt = 256;
    for (uint32_t i = 0; i < cnt; i++) {
        uint64_t st = rq(obj + O_LIST + 8ull * i), as = st ? rq(st + ST_ASSET) : 0;
        lg("station %3u%s %llx asset %llx name %08x", i, i < wh ? " W" : "  ", (unsigned long long)st, (unsigned long long)as, as ? rdw(as + 8) : 0);
    }
    note("Custom dumpx: done");
    return 0;
}

int main(void) {
    g_log = fopen(DIR_ "/custom.log", "a");
    char line[256] = "", mode[16] = ""; unsigned a1 = 0, a2 = 0; FILE *f = fopen(DIR_ "/custom.txt", "r");
    if (f) { if (!fgets(line, sizeof line, f)) line[0] = 0; fclose(f); }
    sscanf(line, "%15s %x %u", mode, &a1, &a2);
    if (!strncmp(line, "emit", 4) || !strncmp(line, "auto", 4)) { unsigned s = 0; sscanf(line + 4, "%u", &s); a1 = s ? s : 120; }
    if (!strncmp(line, "silent", 6)) { unsigned s = 0; sscanf(line + 6, "%u", &s); a1 = s ? s : 300; }
    lg("---- radiocustom: mode '%s' %x %u", mode, a1, a2);
    if (strcmp(mode, "add") && strcmp(mode, "undo") && strcmp(mode, "dump") && strcmp(mode, "label") &&
        strcmp(mode, "emit") && strcmp(mode, "auto") && strcmp(mode, "find") && strcmp(mode, "mem") && strcmp(mode, "silent") && strcmp(mode, "label2") && strcmp(mode, "strfind") && strcmp(mode, "dumpx")) {
        note("Custom: custom.txt = add | undo | dump | label <hex> <idx> | emit <secs> | auto <secs>"); return 1;
    }
    g_pid = find_gta(); uint64_t base = g_pid > 0 ? eboot_base(g_pid) : 0;
    if (g_pid <= 0 || !base) { note("Custom: GTA VI is not running"); return 1; }
    lg("GTA VI pid %d base %llx", g_pid, (unsigned long long)base);
    int r = !strcmp(mode, "add") ? do_add(base) : !strcmp(mode, "undo") ? do_undo(base) :
            !strcmp(mode, "dump") ? do_dump(base) : !strcmp(mode, "emit") ? do_emit(base, (int)a1) :
            !strcmp(mode, "auto") ? do_auto(base, (int)a1) : !strcmp(mode, "find") ? do_find(base) : !strcmp(mode, "mem") ? do_mem(base, line) : !strcmp(mode, "silent") ? do_silent(base, (int)a1) : !strcmp(mode, "label2") ? do_label2(base, line) : !strcmp(mode, "strfind") ? do_strfind(base, line) : !strcmp(mode, "dumpx") ? do_dumpx(base, line) : do_label(base, a1, a2);
    lg("done rc %d", r);
    return r ? 1 : 0;
}
