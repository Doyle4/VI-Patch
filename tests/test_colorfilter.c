/* Native tests of src/colorfilter.h with fake game memory. Run: tests/run.sh */
#include "colorfilter.h"
#include <stdio.h>
#include <stdlib.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* fake memory: the statics page of the game around the timecycle globals + two heap arrays */
#define BASE    0x400000ull
#define ST_RVA  0xD797000u
#define ST_SIZE 0x6000u
#define DICT_VA 0x1000000000ull
#define MODS_VA 0x1000100000ull
#define NMODS   600
#define MODPTR(i) (0x2000000000ull + (uint64_t)(i) * 0x60)
static uint8_t st[ST_SIZE], dict[16 * 8], mods[8 * NMODS];
struct region { uint64_t va; size_t n; uint8_t *p; };
static struct region R[3];
static int fail_rd;
static uint8_t *at(uint64_t va, size_t n) {
    for (int i = 0; i < 3; i++) if (va >= R[i].va && va + n <= R[i].va + R[i].n) return R[i].p + (va - R[i].va);
    return NULL;
}
static int f_rd(void *c, uint64_t va, void *b, size_t n) { (void)c; uint8_t *p = at(va, n); if (fail_rd || !p) return -1; memcpy(b, p, n); return 0; }
static int fail_wr; static uint32_t wlog[16]; static int wn;
static int f_wr(void *c, uint64_t va, const void *b, size_t n) {
    (void)c; uint8_t *p = at(va, n); if (fail_wr || !p) return -1;
    if (wn < 16) wlog[wn++] = (uint32_t)(va - BASE);
    memcpy(p, b, n); return 0;
}
static const struct cf_mem M = { f_rd, f_wr, NULL, BASE };
static void put(uint32_t rva, const void *v, size_t n) { memcpy(st + (rva - ST_RVA), v, n); }
static void get(uint32_t rva, void *v, size_t n) { memcpy(v, st + (rva - ST_RVA), n); }

/* by-name array, sorted ascending: hash -> modifier index */
static const uint32_t DH[8] = { 0x00000010u, 0x17e9ad94u, 0x31ff0742u, 0x45a1580fu, 0x82631cb5u, 0x99b8ce25u, 0xc54d1965u, 0xfffffff0u };
static const int      DI[8] = { 3, 100, 0, 457, 255, 256, 12, 599 };

static void setup(void) {
    memset(st, 0, sizeof st); memset(dict, 0, sizeof dict); memset(mods, 0, sizeof mods); fail_rd = 0; fail_wr = 0; wn = 0;
    R[0] = (struct region){ BASE + ST_RVA, ST_SIZE, st };
    R[1] = (struct region){ DICT_VA, sizeof dict, dict };
    R[2] = (struct region){ MODS_VA, sizeof mods, mods };
    for (int i = 0; i < NMODS; i++) { uint64_t p = MODPTR(i); memcpy(mods + 8 * i, &p, 8); }
    for (int k = 0; k < 8; k++) {
        uint64_t p = MODPTR(DI[k]);
        memcpy(dict + 16 * k, &DH[k], 4); memcpy(dict + 16 * k + 8, &p, 8);
    }
    uint64_t dp = DICT_VA, mp = MODS_VA; uint16_t dn = 8, mn = NMODS;
    put(CF_DICT_PTR, &dp, 8); put(CF_DICT_N, &dn, 2); put(CF_MODS_PTR, &mp, 8); put(CF_MODS_N, &mn, 2);
    int32_t idx = -1; put(CF_OV_IDX, &idx, 4);
}

static void test_find(void) {
    int32_t idx = -9;
    setup();
    for (int k = 0; k < 8; k++) { int32_t i2 = -9; CHECK(cf_find(&M, DH[k], &i2) == 0 && i2 == DI[k]); }
    CHECK(cf_mods_count(&M) == NMODS);
    CHECK(cf_find(&M, 0x45a1580fu, &idx) == 0 && idx == 457);     /* past the first 256-pointer chunk */
    CHECK(cf_find(&M, 0x00000010u, &idx) == 0 && idx == 3);       /* first entry */
    CHECK(cf_find(&M, 0xfffffff0u, &idx) == 0 && idx == 599);     /* last entry, unsigned order */
    CHECK(cf_find(&M, 0x82631cb5u, &idx) == 0 && idx == 255);     /* last of chunk 0 */
    CHECK(cf_find(&M, 0x99b8ce25u, &idx) == 0 && idx == 256);     /* first of chunk 1 */
    CHECK(cf_find(&M, 0x12345678u, &idx) == -1);                  /* not in the array */
    CHECK(cf_find(&M, 0x00000001u, &idx) == -1);                  /* below the first entry */
    CHECK(cf_find(&M, 0xffffffffu, &idx) == -1);                  /* above the last entry */
    fail_rd = 1; CHECK(cf_find(&M, 0x45a1580fu, &idx) == -1); CHECK(cf_mods_count(&M) == -1);
}

static void test_resolve(void) {
    static const struct cf_preset P[] = {
        { "Off", CF_GAME, 0, 0 }, { "Found", CF_GAME, 0x45a1580fu, 6 }, { "Missing", CF_GAME, 0x12345678u, 5 },
        { "Own", CF_VARS, 0x45a1580fu, 5 },
    };
    int32_t idx[4];
    setup();
    CHECK(cf_resolve(&M, P, 4, idx) == 1);
    CHECK(idx[0] == -1 && idx[1] == 457 && idx[2] == -1 && idx[3] == -1);
}

static void slot(uint8_t *on, int32_t *idx, float *s) { get(CF_OV_ON, on, 1); get(CF_OV_IDX, idx, 4); get(CF_OV_STR, s, 4); }
static void game_sets(uint8_t on, int32_t idx, float s) { put(CF_OV_IDX, &idx, 4); put(CF_OV_STR, &s, 4); put(CF_OV_ON, &on, 1); }

static void test_step(void) {
    struct cf_state s = { CF_OFF, -1, 0.0f, -1 };
    uint8_t on; int32_t idx; float str;
    setup();
    CHECK(cf_step(&M, &s, -1, 0.0f) == CF_EV_NONE);                          /* off, slot empty: nothing */
    slot(&on, &idx, &str); CHECK(on == 0 && idx == -1);
    CHECK(cf_step(&M, &s, 457, 0.6f) == CF_EV_WROTE);                        /* apply */
    slot(&on, &idx, &str); CHECK(on == 1 && idx == 457 && str == 0.6f && s.mode == CF_APPLYING);
    CHECK(cf_step(&M, &s, 457, 0.6f) == CF_EV_NONE);                         /* already ours */
    CHECK(cf_step(&M, &s, 457, 0.3f) == CF_EV_WROTE);                        /* strength change */
    slot(&on, &idx, &str); CHECK(str == 0.3f);
    CHECK(cf_step(&M, &s, 12, 0.3f) == CF_EV_WROTE);                         /* other preset: not a takeover */
    slot(&on, &idx, &str); CHECK(idx == 12);
    game_sets(1, 99, 1.0f);
    CHECK(cf_step(&M, &s, 12, 0.3f) == CF_EV_YIELD && s.game_idx == 99);     /* game takes the slot */
    CHECK(cf_step(&M, &s, 12, 0.3f) == CF_EV_NONE);                          /* still the game's */
    slot(&on, &idx, &str); CHECK(on == 1 && idx == 99 && str == 1.0f);
    game_sets(0, 99, 1.0f);
    CHECK(cf_step(&M, &s, 12, 0.3f) == CF_EV_RESUME);                        /* game let go */
    slot(&on, &idx, &str); CHECK(on == 1 && idx == 12 && str == 0.3f && s.mode == CF_APPLYING);
    game_sets(0, 12, 0.3f);
    CHECK(cf_step(&M, &s, 12, 0.3f) == CF_EV_WROTE);                         /* game cleared it: put it back */
    CHECK(cf_step(&M, &s, -1, 0.0f) == CF_EV_CLEARED);                       /* Off while ours: clear */
    slot(&on, &idx, &str); CHECK(on == 0 && idx == -1 && str == 0.0f && s.mode == CF_OFF);
    game_sets(1, 99, 1.0f);
    CHECK(cf_step(&M, &s, -1, 0.0f) == CF_EV_NONE);                          /* Off while the game's: untouched */
    slot(&on, &idx, &str); CHECK(on == 1 && idx == 99);
    CHECK(cf_step(&M, &s, 457, 0.5f) == CF_EV_YIELD);                        /* turned on while the game holds it */
    CHECK(cf_step(&M, &s, -1, 0.0f) == CF_EV_NONE && s.mode == CF_OFF);      /* off while yielded */
    slot(&on, &idx, &str); CHECK(on == 1 && idx == 99);
    fail_rd = 1; CHECK(cf_step(&M, &s, 457, 0.5f) == CF_EV_ERR);
}

static void test_step_failures(void) {
    struct cf_state s = { CF_OFF, -1, 0.0f, -1 };
    uint8_t on; int32_t idx; float str;
    setup();
    CHECK(cf_step(&M, &s, 457, 0.6f) == CF_EV_WROTE);
    CHECK(wn == 3 && wlog[2] == CF_OV_ON);                                   /* apply: on byte last */
    fail_wr = 1;
    CHECK(cf_step(&M, &s, 12, 0.6f) == CF_EV_ERR);                           /* preset change fails */
    fail_wr = 0;
    CHECK(cf_step(&M, &s, 12, 0.6f) == CF_EV_WROTE);                         /* retried, not a takeover */
    slot(&on, &idx, &str); CHECK(on == 1 && idx == 12);
    idx = 12; put(CF_OV_IDX, &idx, 4); str = 0.1f; put(CF_OV_STR, &str, 4);  /* half-written: idx new, strength old */
    s.idx = 457;
    CHECK(cf_step(&M, &s, 12, 0.6f) == CF_EV_WROTE && s.mode == CF_APPLYING); /* still ours */
    fail_wr = 1;
    CHECK(cf_step(&M, &s, -1, 0.0f) == CF_EV_ERR && s.mode == CF_APPLYING);  /* clear fails: kept */
    fail_wr = 0; wn = 0;
    CHECK(cf_step(&M, &s, -1, 0.0f) == CF_EV_CLEARED);                       /* retried */
    CHECK(wn == 3 && wlog[0] == CF_OV_ON);                                   /* clear: on byte first */
    slot(&on, &idx, &str); CHECK(on == 0 && idx == -1 && str == 0.0f && s.mode == CF_OFF);
}

static void test_ui(void) {
    struct cf_ui u = { 0, 0, 0, 0 };
    uint32_t p = 1, s = 6;
    CHECK(cf_ui_update(&u, &p, &s, 1000, 3) == 0);                        /* first sight: restored values */
    CHECK(cf_ui_update(&u, &p, &s, 1100, 3) == 0);
    p = 2;
    CHECK(cf_ui_update(&u, &p, &s, 1200, 3) == CF_UI_PRESET);
    CHECK(s == 6);                                                           /* the strength row is left alone */
    CHECK(cf_ui_update(&u, &p, &s, 3100, 3) == 0);                        /* 1.9 s: not saved yet */
    CHECK(cf_ui_update(&u, &p, &s, 3200, 3) == CF_UI_SAVE);               /* 2 s after the change */
    CHECK(cf_ui_update(&u, &p, &s, 9000, 3) == 0);                        /* saved once */
    s = 9;
    CHECK(cf_ui_update(&u, &p, &s, 9100, 3) == CF_UI_STRENGTH);
    s = 10;
    CHECK(cf_ui_update(&u, &p, &s, 10000, 3) == CF_UI_STRENGTH);          /* new change moves the save */
    CHECK(cf_ui_update(&u, &p, &s, 11100, 3) == 0);
    CHECK(cf_ui_update(&u, &p, &s, 12000, 3) == CF_UI_SAVE);
    s = 15;
    cf_ui_update(&u, &p, &s, 13000, 3); CHECK(s == 10);                   /* clamped */
    p = 7;
    cf_ui_update(&u, &p, &s, 14000, 3); CHECK(p == 0 && u.preset == 0);   /* out of range = Off */
}

static void test_strength(void) {
    static const struct cf_preset P[] = { { "Off", CF_GAME, 0, 0 }, { "A", CF_GAME, 1, 8 } };
    CHECK(cf_strength(P, 2, 1, 0) == 8);                                     /* 0 = the preset's own */
    CHECK(cf_strength(P, 2, 1, 3) == 3 && cf_strength(P, 2, 1, 15) == 10);
    CHECK(cf_strength(P, 2, 0, 0) == 0 && cf_strength(P, 2, 5, 4) == 0);     /* Off / out of range */
}

static void test_cfg(void) {
    uint32_t p = 99, s = 99; char b[256];
    CHECK(cf_cfg_parse("# x\npreset=3\nstrength=7\n", &p, &s) == 0 && p == 3 && s == 7);
    CHECK(cf_cfg_parse("preset = 2\r\nstrength= 10\r\n", &p, &s) == 0 && p == 2 && s == 10);
    CHECK(cf_cfg_parse("preset=1\n", &p, &s) == -1);
    CHECK(cf_cfg_format(b, sizeof b, 4, 5) > 0);
    CHECK(cf_cfg_parse(b, &p, &s) == 0 && p == 4 && s == 5);
    CHECK(b[0] == '#');
}

static void test_adopt(void) {
    const int32_t idx[3] = { -1, 457, 12 };
    struct cf_state s = { CF_OFF, -1, 0.0f, -1 };
    setup();
    CHECK(cf_adopt(&M, &s, idx, 3) == 0 && s.mode == CF_OFF);                 /* slot off: nothing */
    game_sets(1, 99, 1.0f);
    CHECK(cf_adopt(&M, &s, idx, 3) == 0 && s.mode == CF_OFF);                 /* the game's index */
    game_sets(1, 12, 0.7f);
    CHECK(cf_adopt(&M, &s, idx, 3) == 1 && s.mode == CF_APPLYING && s.idx == 12);
    CHECK(cf_step(&M, &s, -1, 0.0f) == CF_EV_CLEARED);                         /* Off works again */
}

int main(void) {
    test_find(); test_resolve(); test_step(); test_step_failures(); test_adopt(); test_ui(); test_strength(); test_cfg();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
