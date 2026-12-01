/* Color filter: the game's own timecycle modifiers as a live color look (VI-PATCH rows Color filter / Filter strength).
 * Pure logic, no PS5 headers: game memory goes through struct cf_mem, so tests/test_colorfilter.c runs it natively.
 * How the game applies a look: see the address comments below. */
#ifndef COLORFILTER_H
#define COLORFILTER_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CF_MODS_PTR 0xD797170u   /* u64 -> array of modifier pointers (index = what the override slot takes) */
#define CF_MODS_N   0xD797178u   /* u16 count */
#define CF_DICT_PTR 0xD797188u   /* u64 -> 16-byte {u32 joaat(name), u32, u64 modifier}, sorted ascending (unsigned) */
#define CF_DICT_N   0xD797190u   /* u16 count */
#define CF_OV_IDX   0xD79C5A4u   /* i32: override slot, applied every frame (0xA72810) while CF_OV_ON == 1 */
#define CF_OV_STR   0xD79C5A8u   /* f32 strength */
#define CF_OV_ON    0xD79C5ACu   /* u8 */

enum { CF_GAME = 0, CF_VARS = 1 };   /* CF_VARS = own {var, value} list: phase 2, not applied yet */
struct cf_preset { const char *name; uint8_t kind; uint32_t hash; uint8_t def_strength; };

/* rd / wr return 0 when the whole range was read / written */
struct cf_mem {
    int (*rd)(void *ctx, uint64_t va, void *buf, size_t n);
    int (*wr)(void *ctx, uint64_t va, const void *buf, size_t n);
    void *ctx; uint64_t base;
};

static int cf_mods_count(const struct cf_mem *m) {
    uint16_t n = 0;
    return m->rd(m->ctx, m->base + CF_MODS_N, &n, 2) ? -1 : n;
}

/* name hash -> index in the modifier pointer array (binary search by name, then the pointer's position) */
static int cf_find(const struct cf_mem *m, uint32_t hash, int32_t *idx) {
    uint64_t dp = 0, mp = 0, mod = 0; uint16_t dn = 0, mn = 0; uint32_t h = 0;
    if (m->rd(m->ctx, m->base + CF_DICT_PTR, &dp, 8) || m->rd(m->ctx, m->base + CF_DICT_N, &dn, 2) ||
        m->rd(m->ctx, m->base + CF_MODS_PTR, &mp, 8) || m->rd(m->ctx, m->base + CF_MODS_N, &mn, 2) || !dp || !mp) return -1;
    uint32_t lo = 0, hi = dn;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (m->rd(m->ctx, dp + (uint64_t)mid * 16, &h, 4)) return -1;
        if (h < hash) lo = mid + 1; else hi = mid;
    }
    if (lo >= dn || m->rd(m->ctx, dp + (uint64_t)lo * 16, &h, 4) || h != hash) return -1;
    if (m->rd(m->ctx, dp + (uint64_t)lo * 16 + 8, &mod, 8) || !mod) return -1;
    for (uint32_t i = 0; i < mn; i += 256) {
        uint64_t buf[256]; uint32_t k = mn - i < 256 ? mn - i : 256;
        if (m->rd(m->ctx, mp + (uint64_t)i * 8, buf, k * 8)) return -1;
        for (uint32_t j = 0; j < k; j++) if (buf[j] == mod) { *idx = (int32_t)(i + j); return 0; }
    }
    return -1;
}

/* idx[i] for every preset: -1 for Off (0), CF_VARS and presets the game does not have. Returns how many were found. */
static int cf_resolve(const struct cf_mem *m, const struct cf_preset *p, int n, int32_t *idx) {
    int ok = 0;
    for (int i = 0; i < n; i++) {
        idx[i] = -1;
        if (i == 0 || p[i].kind != CF_GAME) continue;
        if (!cf_find(m, p[i].hash, &idx[i])) ok++;
    }
    return ok;
}

/* ---- override slot. The game also uses it for its own effects: while it holds another index we step aside. */
enum { CF_OFF, CF_APPLYING, CF_YIELDED };
enum { CF_EV_NONE, CF_EV_WROTE, CF_EV_YIELD, CF_EV_RESUME, CF_EV_CLEARED, CF_EV_ERR };
struct cf_state { int mode; int32_t idx; float strength; int32_t game_idx; };   /* start: { CF_OFF, -1, 0.0f, -1 } */

static int cf_slot_rd(const struct cf_mem *m, uint8_t *on, int32_t *idx, float *s) {
    return m->rd(m->ctx, m->base + CF_OV_ON, on, 1) || m->rd(m->ctx, m->base + CF_OV_IDX, idx, 4) ||
           m->rd(m->ctx, m->base + CF_OV_STR, s, 4);
}
/* index and strength first, the on byte last: the game never applies a half-written slot */
static int cf_slot_wr(const struct cf_mem *m, uint8_t on, int32_t idx, float s) {
    return m->wr(m->ctx, m->base + CF_OV_IDX, &idx, 4) || m->wr(m->ctx, m->base + CF_OV_STR, &s, 4) ||
           m->wr(m->ctx, m->base + CF_OV_ON, &on, 1);
}
/* clear: the on byte first, so the game never applies index -1 */
static int cf_slot_clear(const struct cf_mem *m) {
    uint8_t on = 0; int32_t idx = -1; float s = 0.0f;
    return m->wr(m->ctx, m->base + CF_OV_ON, &on, 1) || m->wr(m->ctx, m->base + CF_OV_IDX, &idx, 4) ||
           m->wr(m->ctx, m->base + CF_OV_STR, &s, 4);
}

/* one step (every ~100 ms). want_idx < 0 = filter off. */
static int cf_step(const struct cf_mem *m, struct cf_state *st, int32_t want_idx, float want_s) {
    uint8_t on = 0; int32_t idx = -1; float s = 0.0f;
    if (cf_slot_rd(m, &on, &idx, &s)) return CF_EV_ERR;
    /* ours: what we wrote last, or what we were writing when a write failed half way (idx already new).
       A game effect that uses the very same index is taken for ours: accepted, the index cannot tell them apart.
       The payload thread is not synchronized with the game: a game write between our read and write is
       overwritten once and sorted out on the next step. */
    int ours = st->mode == CF_APPLYING && on == 1 && (idx == st->idx || idx == want_idx);
    if (want_idx < 0) {                                   /* off: clear only what we wrote */
        if (!ours) { st->mode = CF_OFF; return CF_EV_NONE; }
        if (cf_slot_clear(m)) return CF_EV_ERR;           /* still APPLYING: retried next step */
        st->mode = CF_OFF; return CF_EV_CLEARED;
    }
    if (st->mode == CF_YIELDED) {
        if (on == 1) return CF_EV_NONE;
        if (cf_slot_wr(m, 1, want_idx, want_s)) return CF_EV_ERR;   /* still YIELDED: retried */
        st->mode = CF_APPLYING; st->idx = want_idx; st->strength = want_s;
        return CF_EV_RESUME;
    }
    if (on == 1 && !ours) { st->mode = CF_YIELDED; st->game_idx = idx; return CF_EV_YIELD; }
    if (ours && idx == want_idx && s == want_s) return CF_EV_NONE;   /* same values we wrote: exact compare is fine */
    if (cf_slot_wr(m, 1, want_idx, want_s)) return CF_EV_ERR;
    st->mode = CF_APPLYING; st->idx = want_idx; st->strength = want_s;
    return CF_EV_WROTE;
}

/* after a payload restart the slot may still hold a filter we wrote: take it back as ours (any of our preset
   indices counts, like the same-index rule in cf_step). Returns 1 when taken back. */
static int cf_adopt(const struct cf_mem *m, struct cf_state *st, const int32_t *idx, int n) {
    uint8_t on = 0; int32_t cur = -1; float s = 0.0f;
    if (cf_slot_rd(m, &on, &cur, &s) || on != 1 || cur < 0) return 0;
    for (int i = 1; i < n; i++)
        if (idx[i] == cur) { st->mode = CF_APPLYING; st->idx = cur; st->strength = s; st->game_idx = -1; return 1; }
    return 0;
}

/* ---- rows: Color filter (preset 0..n-1, 0 = Off) and Filter strength (0..10 = 0..100 %) */
struct cf_ui { int init; uint32_t preset, strength; int64_t save_at; };   /* start: all zero */
enum { CF_UI_PRESET = 1, CF_UI_STRENGTH = 2, CF_UI_SAVE = 4 };
#define CF_SAVE_DELAY_MS 2000

/* rows as read from the game. May clamp *preset_row / *strength_row: the caller writes changed values back.
   Never changes a row on its own otherwise: the game's menu does not show values written while it is open.
   CF_UI_SAVE comes once, 2 s after the last change. */
static int cf_ui_update(struct cf_ui *u, uint32_t *preset_row, uint32_t *strength_row, int64_t now_ms, int n) {
    int f = 0;
    if (*preset_row >= (uint32_t)n) *preset_row = 0;
    if (*strength_row > 10) *strength_row = 10;
    if (!u->init) { u->init = 1; u->preset = *preset_row; u->strength = *strength_row; return 0; }
    if (*preset_row != u->preset) { u->preset = *preset_row; f |= CF_UI_PRESET; }
    if (*strength_row != u->strength) { u->strength = *strength_row; f |= CF_UI_STRENGTH; }
    if (f) u->save_at = now_ms + CF_SAVE_DELAY_MS;
    else if (u->save_at && now_ms >= u->save_at) { u->save_at = 0; f |= CF_UI_SAVE; }
    return f;
}

/* Filter strength row: 0 = the preset's own strength, 1..10 = 10..100 %. Returns 0..10. */
static uint32_t cf_strength(const struct cf_preset *p, int n, uint32_t preset, uint32_t row) {
    if (preset >= (uint32_t)n) return 0;
    return row ? (row > 10 ? 10 : row) : p[preset].def_strength;
}

/* ---- /data/vi-patch/colorfilter.txt: "preset=<n>" and "strength=<0..10>" (spaces around '=' allowed) */
static int cf_cfg_key(const char *t, const char *key, uint32_t *v) {
    size_t kl = strlen(key);
    for (const char *l = t; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
        while (*l == ' ' || *l == '\t') l++;
        if (strncmp(l, key, kl)) continue;
        const char *q = l + kl;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') continue;
        unsigned x;
        if (sscanf(q + 1, " %u", &x) == 1) { *v = x; return 0; }
    }
    return -1;
}
static int cf_cfg_parse(const char *text, uint32_t *preset, uint32_t *strength) {
    uint32_t p, s;
    if (cf_cfg_key(text, "preset", &p) || cf_cfg_key(text, "strength", &s)) return -1;
    *preset = p; *strength = s;
    return 0;
}
static int cf_cfg_format(char *buf, size_t n, uint32_t preset, uint32_t strength) {
    return snprintf(buf, n, "# VI-Patch Color filter (VI-PATCH tab rows). Kept by the payload: preset 0 = Off,\n"
                            "# strength 0 = the filter's own, 1..10 = 10..100 %%.\npreset=%u\nstrength=%u\n", preset, strength);
}

#endif
