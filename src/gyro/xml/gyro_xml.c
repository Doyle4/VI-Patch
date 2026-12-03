/* VI-Patch gyro aim, XML build (GYRO-AIM.md). Same camera method as the payload build (runs/gyroaim/gyro.c v10;
 * method: Gyro4All by gfgerard, MIT): gameplay director (global RVA 0xADB8A30) -> active camera +0x230 ->
 * third-person heading +0x2E70 / pitch +0x2E74 (vtable 0xA2DF1D8), first-person heading +0x2CA0 / pitch +0x2CA4
 * (vtable 0xA2DEF70). Hold L2 on foot and turn the controller.
 *
 * XML differences: there is no payload to write data back after the game clears its bss once after start, so
 *  - no constants in memory: every float is built from an immediate (K(bits): movd from a GPR, opaque to the compiler,
 *    so it can't be folded into a .rodata load) and the link fails if anything lands in .rodata;
 *  - fixed settings: L2, sensitivity 1:1 (yaw and pitch), dead zone 0.01 rad/s, third + first person;
 *  - the state (frame time, gravity filter, aim frames) lives in bss and simply starts again from 0 after the clear.
 */
typedef unsigned char u8; typedef unsigned int u32; typedef unsigned long long u64;

struct S { u64 tprev; float grav[3]; u32 aimf; u32 frames, applied, wrote, miss; };

extern u64 GPDIR __attribute__((visibility("hidden")));
extern const u8 VT_TP[] __attribute__((visibility("hidden")));
extern const u8 VT_FP[] __attribute__((visibility("hidden")));

static inline float K(u32 bits) { float f; __asm__("movd %1, %0" : "=x"(f) : "r"(bits)); return f; }
#define F0      K(0x00000000u)
#define FDZ     K(0x3c23d70au)   /* 0.01 rad/s dead zone */
#define FUS     K(0x358637bdu)   /* 1e-6 */
#define FDTLO   K(0x3b03126fu)   /* 0.002 */
#define FDTHI   K(0x3dcccccdu)   /* 0.1 */
#define FDTDEF  K(0x3ccccccdu)   /* 0.025 */
#define F4      K(0x40800000u)   /* 4.0 */
#define FM4     K(0xc0800000u)   /* -4.0 */
#define FGF     K(0x3da3d70au)   /* 0.08 gravity filter */
#define FHALF   K(0x3f000000u)   /* 0.5 */
#define FQ      K(0x3e800000u)   /* 0.25 heading check */
#define FPI     K(0x40490fdbu)   /* pi */
#define FMPI    K(0xc0490fdbu)   /* -pi */
#define F2PI    K(0x40c90fdbu)   /* 2 pi */
#define FPI2    K(0x3fc90fdbu)   /* pi / 2 */
#define FA1     K(0xbd3e7316u)   /* -0.0464964749 */
#define FA2     K(0x3e232344u)   /* 0.15931422 */
#define FA3     K(0xbea7be2cu)   /* -0.327622764 */
#define F16     K(0x3fcccccdu)   /* 1.6 */
#define FM16    K(0xbfcccccdu)   /* -1.6 */
#define F14     K(0x3fb33333u)   /* 1.4 */
#define FM14    K(0xbfb33333u)   /* -1.4 */

static float fabs_(float x) { return x < F0 ? F0 - x : x; }
static float sqrt_(float x) { float r; __asm__("sqrtss %1, %0" : "=x"(r) : "x"(x)); return r; }
static float dzone(float w) { float dz = FDZ, a = fabs_(w); return a <= dz ? F0 : (w > F0 ? a - dz : dz - a); }
__attribute__((section(".text2"), noinline)) static float atan2_(float y, float x) {
    float ax = fabs_(x), ay = fabs_(y);
    if (ax == F0 && ay == F0) return F0;
    float a = ax < ay ? ax / ay : ay / ax, q = a * a;
    float r = ((FA1 * q + FA2) * q + FA3) * q * a + a;
    if (ay > ax) r = FPI2 - r;
    if (x < F0) r = FPI - r;
    return y < F0 ? F0 - r : r;
}
/* active camera's heading field (pitch right after it), checked against the frame's own heading */
__attribute__((section(".text2"), noinline)) static float *camera(void) {
    u64 d = GPDIR; if (d < 0x100000000ull || (d & 7)) return 0;
    u64 c = *(const u64 *)(d + 0x230); if (c < 0x100000000ull || (c & 0xF)) return 0;
    u64 vt = *(const u64 *)c;
    float *hp;
    if (vt == (u64)VT_TP) hp = (float *)(c + 0x2E70);
    else if (vt == (u64)VT_FP) hp = (float *)(c + 0x2CA0);
    else return 0;
    const float *w = (const float *)(c + 0x30);
    float e = *hp - atan2_(F0 - w[0], w[1]);
    if (e > FPI) e -= F2PI; else if (e < FMPI) e += F2PI;
    if (!(fabs_(e) < FQ)) return 0;
    return hp;
}

void gyro(u8 *buf, struct S *s, u64 radio, u32 freecam) {
    s->frames++;
    float *g = (float *)(buf + 0x28);
    const float *ac = (const float *)(buf + 0x1C);
    u64 t = *(const u64 *)(buf + 0x50);
    float dt = (float)(t - s->tprev) * FUS; s->tprev = t;
    if (!(dt > FDTLO && dt < FDTHI)) dt = FDTDEF;
    for (int i = 0; i < 3; i++) {                         /* gravity: slow filter of the accelerometer */
        float a = ac[i]; if (!(a == a) || a > F4 || a < FM4) a = s->grav[i];
        s->grav[i] += FGF * (a - s->grav[i]);
        if (!(s->grav[i] == s->grav[i])) s->grav[i] = F0;
    }
    if (freecam) return;
    if (!(*(u32 *)buf & 0x100)) { s->aimf = 0; return; }   /* L2 */
    if (radio && *(u64 *)(radio + 0xF98)) return;          /* in a vehicle: L2 = brake */
    s->applied++;
    float gx = s->grav[0], gy = s->grav[1], gz = s->grav[2], n = sqrt_(gx * gx + gy * gy + gz * gz), wyaw;
    if (n > FHALF) wyaw = (g[0] * gx + g[1] * gy + g[2] * gz) / n;   /* player space: about gravity */
    else wyaw = g[1];
    wyaw = dzone(wyaw);
    float wx = dzone(g[0]);
    float ay = (F0 - wyaw) * dt, ap = wx * dt;            /* sensitivity 1: yaw right +, pitch up + (radians) */
    if (s->aimf < 6) { s->aimf++; return; }               /* the aim camera settles after L2 */
    if (ay == F0 && ap == F0) return;
    float *hp = camera();
    if (!hp) { s->miss++; return; }
    if (ay != F0) {
        float h = hp[0] - ay;
        if (h > FPI) h -= F2PI; else if (h < FMPI) h += F2PI;
        if (h == h) hp[0] = h;
    }
    if (ap != F0) {
        const float *lim = hp - 8;                        /* pitch limits {min, max} */
        float p = hp[1] + ap, lo = lim[0], hi = lim[1];
        if (!(lo < F0 && lo > FM16)) lo = FM14;
        if (!(hi > F0 && hi < F16)) hi = F14;
        if (p > hi) p = hi; else if (p < lo) p = lo;
        if (p == p) hp[1] = p;
    }
    s->wrote++;
}
