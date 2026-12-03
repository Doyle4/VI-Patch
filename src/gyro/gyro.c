/* VI-Patch gyro aim v5 (GYRO-AIM.md). Runs in the game: called from the cave right after scePadReadState
 * in CPad::Update, pad 0 only, with the raw ScePadData buffer. Freestanding, no libc.
 *
 * v6: the camera keeps its heading (radians, grows to the left) at +0x2E70 (console-found 2026-12-01: a write there
 * turns the view by exactly that much and stays); the +0x2E0 front is rebuilt each frame (v5 wrote it: no effect).
 * Pitch = the float right after the heading. First person: heading +0x2CA0 (other camera class).
 * v5 = direct camera turn, the method of Gyro4All's RAGE module (gfgerard/Gyro4All, MIT; RDR2 turns the active camera's
 * stored front): GTA VI's gameplay director (global RVA 0xADB8A30) -> active camera (+0x230) -> stored front, a unit
 * world vector at camera +0x2E0 that the camera keeps between frames. Each frame the gyro's angle (rad/s x dt x
 * sensitivity) rotates that vector: yaw about the world up axis, pitch in the vertical plane. No right stick, so no
 * stick curve / acceleration / dead zone in the way: the camera moves exactly with the controller.
 * Yaw in player space (rotation about gravity), soft smoothing of small moves only.
 *
 * ScePadData: +0 u32 buttons (L2 0x100), +4 lx ly rx ry (u8), +0x1C accel xyz (g), +0x28 gyro xyz (rad/s), +0x50 time (us).
 */
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64;

struct S {                      /* bss 0xE7C6B00 */
    u32 mask;                   /* +00 remote: 1 OR buttons, 2 sticks, 8 gyro (constant), 0x10 gyro pulse (fgn frames) */
    u32 btn;                    /* +04 */
    u8  stick[4];               /* +08 */
    u8  trig[2], _p0[2];        /* +0C */
    float fg[3]; u32 fgn;       /* +10 fake gyro, +1C pulse frames left */
    u32 mode;                   /* +20 0 off, 1 while L2, 2 always */
    float sens_yaw, sens_pitch; /* +24 +28 (negative = invert) */
    float dz;                   /* +2C deadzone rad/s */
    float smooth;               /* +30 soft smoothing threshold rad/s (0 = off) */
    u32 frames, applied;        /* +34 +38 */
    u32 wrote;                  /* +3C frames the camera front was turned */
    float seen[3]; u32 local;   /* +40 gyro seen, +4C 1 = local yaw (gyro y + roll x z), 0 = player space */
    float bias[3]; u32 miss;    /* +50, +5C frames with no usable camera */
    float hy[4], hp[4];         /* +60 smoothing history (yaw, pitch) */
    u32 hi; u32 ver;            /* +80 history index, +84 version */
    float dtacc;                /* +88 seconds of pulse played */
    float tot[2];               /* +8C total turn applied yaw / pitch (deg, test) */
    u64 tprev;                  /* +98 */
    float grav[3];              /* +A0 filtered gravity */
    u64 cam;                    /* +B0 camera turned last */
    float roll;                 /* +B8 roll mix for local mode */
    u32 aimf;                   /* +BC frames since L2 went down */
    u32 tpoff, fpoff;           /* +C0 +C4 1 = no gyro in third / first person (VI-PATCH rows) */
    float hv, pv;               /* +C8 +CC heading / pitch read from the frame (debug) */
};

extern u64 GPDIR __attribute__((visibility("hidden")));
extern const u8 VT_TP[] __attribute__((visibility("hidden")));     /* third-person camera vtable: heading +0x2E70 */
extern const u8 VT_FP[] __attribute__((visibility("hidden")));     /* first-person camera vtable: heading +0x2CA0 */        /* gameplay director pointer (global) */

static const float KGUARD[1] = { 1234.5f };          /* lives in bss with the other constants: 0 = cleared by the game */
static float fabsf_(float x) { return x < 0 ? -x : x; }
static float sqrtf_(float x) { return __builtin_sqrtf(x); }
static float dzone(float w, float dz) { float a = fabsf_(w); return a <= dz ? 0.0f : (w > 0 ? a - dz : dz - a); }
/* small angle (radians, |a| < ~0.3 per frame): sin / cos */
static float sin_(float a) { float a2 = a * a; return a * (1.0f - a2 * (1.0f / 6.0f) * (1.0f - a2 * 0.05f)); }
static float cos_(float a) { float a2 = a * a; return 1.0f - a2 * 0.5f * (1.0f - a2 * (1.0f / 12.0f)); }
__attribute__((section(".text2"), noinline)) static float atan2_(float y, float x) {        /* radians, ~1e-4 error */
    float ax = fabsf_(x), ay = fabsf_(y);
    if (ax == 0.0f && ay == 0.0f) return 0.0f;
    float a = ax < ay ? ax / ay : ay / ax, q = a * a;
    float r = ((-0.0464964749f * q + 0.15931422f) * q - 0.327622764f) * q * a + a;
    if (ay > ax) r = 1.57079637f - r;
    if (x < 0) r = 3.14159274f - r;
    return y < 0 ? -r : r;
}
/* soft tiered smoothing (small moves averaged over 4 frames, big moves raw) */
static float soft(float *h, u32 i, float w, float thr) {
    h[i & 3] = w;
    if (!(thr > 0.0f)) return w;
    float avg = 0.25f * (h[0] + h[1] + h[2] + h[3]);
    float k = (fabsf_(w) - 0.5f * thr) / (0.5f * thr); k = k < 0 ? 0 : k > 1 ? 1 : k;
    return w * k + avg * (1.0f - k);
}

/* the active camera's heading field (pitch right after it), by camera class, checked: within 0.25 rad of the frame's
   own heading. Both cameras keep {heading limits, pitch limits} 0x30 / 0x20 before it (console-found 2026-12-01). */
__attribute__((section(".text2"), noinline)) static float *camera(struct S *s) {
    u64 d = GPDIR; if (d < 0x100000000ull || (d & 7)) return 0;
    u64 c = *(const u64 *)(d + 0x230); if (c < 0x100000000ull || (c & 0xF)) return 0;
    u64 vt = *(const u64 *)c;
    float *hp;
    if (vt == (u64)VT_TP) { if (s->tpoff) return 0; hp = (float *)(c + 0x2E70); }
    else if (vt == (u64)VT_FP) { if (s->fpoff) return 0; hp = (float *)(c + 0x2CA0); }
    else return 0;
    const float *w = (const float *)(c + 0x30);
    float h = atan2_(-w[0], w[1]);
    s->hv = h;
    float e = *hp - h;
    if (e > 3.14159274f) e -= 6.28318548f; else if (e < -3.14159274f) e += 6.28318548f;
    if (!(fabsf_(e) < 0.25f)) return 0;
    s->cam = c;
    return hp;
}

void gyro(u8 *buf, struct S *s, u64 radio, u32 freecam) {
    s->frames++;
    s->ver = 0x47595235;                                  /* "5RYG" */
    u32 m = s->mask;
    if (m & 1) *(u32 *)buf |= s->btn;
    if (m & 2) { buf[4] = s->stick[0]; buf[5] = s->stick[1]; buf[6] = s->stick[2]; buf[7] = s->stick[3]; }
    if (m & 4) { buf[8] = s->trig[0]; buf[9] = s->trig[1]; }
    float *g = (float *)(buf + 0x28);
    const float *ac = (const float *)(buf + 0x1C);
    u64 t = *(const u64 *)(buf + 0x50);
    float dt = (float)(t - s->tprev) * 1e-6f; s->tprev = t;
    if (!(dt > 0.002f && dt < 0.1f)) dt = 0.025f;
    if (m & 8) { g[0] = s->fg[0]; g[1] = s->fg[1]; g[2] = s->fg[2]; }
    if (m & 0x10) {                                       /* test pulse: fg for fgn frames, then still */
        if (s->fgn) { s->fgn--; s->dtacc += dt; g[0] = s->fg[0]; g[1] = s->fg[1]; g[2] = s->fg[2]; }
        else { g[0] = g[1] = g[2] = 0.0f; }
    }
    s->seen[0] = g[0]; s->seen[1] = g[1]; s->seen[2] = g[2];
    for (int i = 0; i < 3; i++) {                         /* gravity: slow filter of the accelerometer */
        float a = ac[i]; if (!(a == a) || a > 4.0f || a < -4.0f) a = s->grav[i];
        s->grav[i] += 0.08f * (a - s->grav[i]);
        if (!(s->grav[i] == s->grav[i])) s->grav[i] = 0.0f;
    }
    if (!s->mode || freecam) return;
    if (s->mode == 1 && !(*(u32 *)buf & 0x100)) { s->aimf = 0; return; }
    if (radio && *(u64 *)(radio + 0xF98)) return;        /* in a vehicle: L2 = brake */
    if (*(const volatile u32 *)&KGUARD[0] != 0x449A5000u) return;   /* constants not written back yet */
    s->applied++;

    float wx = g[0] - s->bias[0], wyaw;
    if (s->local) wyaw = (g[1] - s->bias[1]) + s->roll * (g[2] - s->bias[2]);
    else {
        float gx = s->grav[0], gy = s->grav[1], gz = s->grav[2], n = sqrtf_(gx * gx + gy * gy + gz * gz);
        if (n > 0.5f) wyaw = ((g[0] - s->bias[0]) * gx + (g[1] - s->bias[1]) * gy + (g[2] - s->bias[2]) * gz) / n;
        else wyaw = g[1] - s->bias[1];
    }
    wyaw = soft(s->hy, s->hi, dzone(wyaw, s->dz), s->smooth);
    wx = soft(s->hp, s->hi, dzone(wx, s->dz), s->smooth);
    s->hi++;
    /* angles this frame (radians): yaw right +, pitch up + ; the aim camera settles for 6 frames after L2 */
    float ay = -wyaw * s->sens_yaw * dt, ap = wx * s->sens_pitch * dt;
    if (s->aimf < 6) { s->aimf++; return; }
    if (ay == 0.0f && ap == 0.0f) return;
    float *hp = camera(s);
    if (!hp) { s->miss++; return; }
    if (ay != 0.0f) {
        float h = hp[0] - ay;                             /* heading grows to the left: yaw right = minus */
        if (h > 3.14159274f) h -= 6.28318548f; else if (h < -3.14159274f) h += 6.28318548f;
        if (h == h) hp[0] = h;
    }
    if (ap != 0.0f) {
        const float *lim = hp - 8;                        /* pitch limits {min, max} */
        float p = hp[1] + ap, lo = lim[0], hi = lim[1];
        if (!(lo < 0.0f && lo > -1.6f)) lo = -1.4f;
        if (!(hi > 0.0f && hi < 1.6f)) hi = 1.4f;
        if (p > hi) p = hi; else if (p < lo) p = lo;
        if (p == p) hp[1] = p;
    }
    s->wrote++;
    s->tot[0] += ay * 57.29578f; s->tot[1] += ap * 57.29578f;
}
