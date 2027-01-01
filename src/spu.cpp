#include "spu.h"
#include "os.h"
#include "video.h"
#include <algorithm>
#include <atomic>
#include <cstring>
struct Voice { int volL = 0, volR = 0; uint32_t pitch = 0x3fff, adsr1 = 0x000f, adsr2 = 0x1fc0, ssa = 0, lsa = 0; uint32_t nax = 0; int phase = 0; int32_t env = 0; uint32_t envCount = 0; int s1 = 0, s2 = 0; uint32_t pos = 0; bool loopSet = false; int16_t buf[3 + 28]; }; // phase: 0 off 1 attack 2 decay 3 sustain 4 release
static Voice V[2][24]; static uint8_t mem[2 << 20]; static uint32_t endx[2]; static int master[2][2] = {{0x3fff, 0x3fff}, {0x3fff, 0x3fff}}; uint32_t spu_active; uint64_t spu_us; uint32_t spu_sum, spu_mixes, spu_top, spu_unpack, spu_blocks, spu_ready;
struct Lock { static std::atomic_flag f; Lock() { while (f.test_and_set(std::memory_order_acquire)) hostSleepUs(50); } ~Lock() { f.clear(std::memory_order_release); } }; std::atomic_flag Lock::f = ATOMIC_FLAG_INIT;
static int vol(uint32_t v) { if (v & 0x8000) return (v & 0x7f) << 8 & 0x7fff; int x = v & 0x7fff; if (x & 0x4000) x -= 0x8000; return x * 2; } // sweeps are not used by the game: held at their level
#ifdef __arm__
static inline int sat16(int x) { int r; __asm__("ssat %0, #16, %1" : "=r"(r) : "r"(x)); return r; }
static inline int sat6(int x) { int r; __asm__("ssat %0, #16, %1, asr #6" : "=r"(r) : "r"(x)); return r; } // shift and limit in one
static inline int mac(int a, int b, int c) { int r; __asm__("smlabb %0, %1, %2, %3" : "=r"(r) : "r"(a), "r"(b), "r"(c)); return r; }
#else
static inline int sat16(int x) { return std::max(-32768, std::min(32767, x)); }
static inline int sat6(int x) { return sat16(x >> 6); }
static inline int mac(int a, int b, int c) { return a * b + c; }
#endif
// Unpacks the next 28 samples to o. False when this is the block that silences the voice.
static bool decode(Voice &v, int core, int n, int16_t *o)
{
    static const int F[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}}; const uint8_t *b = mem + (v.nax & 0x1ffff0); const int sh = 10 + std::min(b[0] & 15, 12), fi = std::min(b[0] >> 4, 4), fl = b[1]; if (fl & 4) { if (!v.loopSet) v.lsa = v.nax; }
    int s1 = v.s1, s2 = v.s2; const int a = F[fi][0], c = F[fi][1]; __builtin_prefetch(b + 32);
    for (int w = 0; w < 4; ++w)
    { // the new sample (times 64) and the part of the one before last are added up ahead, only the last one has to be waited for
        uint32_t x; memcpy(&x, b + w * 4, 4); int i = 4; if (!w) { x >>= 16; i = 2; }
        for (; i; --i, x >>= 8, o += 2)
        {
            const int p = mac(s2, c, ((int32_t)(x << 28) >> sh) + 32), q = mac(s1, c, ((int32_t)((x & 0xf0) << 24) >> sh) + 32);
            s2 = sat6(mac(s1, a, p)); o[0] = (int16_t)s2; s1 = sat6(mac(s2, a, q)); o[1] = (int16_t)s1;
        }
    }
    v.s1 = s1; v.s2 = s2; if (fl & 1) { endx[core] |= 1u << n; v.nax = v.lsa & 0x1ffff0; if (!(fl & 2)) return false; } else v.nax = (v.nax + 16) & 0x1ffff0; return true;
}
static void envStep(Voice &v, int n)
{ // n samples at once is close enough for the short blocks used here, except in the attack, which is stepped finely
    while (n > 0)
    {
        int rate; bool down, expo; const int sl = ((v.adsr1 & 15) + 1) * 0x800;
        switch (v.phase) { case 1: rate = v.adsr1 >> 8 & 127; down = false; expo = v.adsr1 & 0x8000; break; case 2: rate = (v.adsr1 >> 4 & 15) * 4; down = true; expo = true; break; case 3: rate = v.adsr2 >> 6 & 127; down = v.adsr2 & 0x4000; expo = v.adsr2 & 0x8000; break; case 4: rate = (v.adsr2 & 31) * 4; down = true; expo = v.adsr2 & 0x20; break; default: return; }
        if (rate == 127 || (v.phase == 3 && rate >= 124 && !down)) return; const int shift = rate >> 2; int step = down ? -8 + (rate & 3) : 7 - (rate & 3); if (shift < 11) step <<= 11 - shift; uint32_t inc = shift > 11 ? 0x8000u >> (shift - 11) : 0x8000u; if (!inc) inc = 1; if (expo && !down && v.env > 0x6000) inc >>= 2;
        const uint32_t need = v.envCount >= 0x8000 ? 1 : (0x8000 - v.envCount + inc - 1) >> __builtin_ctz(inc); /* always a power of two; the processor cannot divide */ const int k = (int)std::min<uint32_t>(need ? need : 1, n); v.envCount += inc * k; n -= k; if (v.envCount < 0x8000) continue; v.envCount -= 0x8000; if (expo && down) step = std::min(-1, step * v.env >> 15);
        v.env = std::max(0, std::min(0x7fff, v.env + step)); if (v.phase == 1 && v.env >= 0x7fff) v.phase = 2; if (v.phase == 2 && v.env <= sl) v.phase = 3; if (v.phase == 4 && v.env <= 0) { v.phase = 0; return; }
    }
}
// Part of one voice: four-point curve like the chip's own smoothing (from a table of 1024 places between two samples), volume, left and right.
alignas(32) static int16_t curve[1024][4]; static bool curveMade;
static void makeCurve()
{
    for (int k = 0; k < 1024; ++k) { const float f = (k + 0.5f) / 1024; const float c[4] = {0.5f * f * (-1 + f * (2 - f)), 1 + 0.5f * f * f * (-5 + 3 * f), 0.5f * f * (1 + f * (4 - 3 * f)), 0.5f * f * f * (f - 1)}; for (int i = 0; i < 4; ++i) curve[k][i] = (int16_t)(c[i] * 16384 + (c[i] < 0 ? -0.5f : 0.5f)); } curveMade = true;
}
static uint32_t resample1(const int16_t *buf, uint32_t pos, uint32_t step, int run, float &e, float de, float gl, float gr, float *l, float *r)
{
    for (; run > 0; --run) { const int16_t *s = buf + (pos >> 12), *c = curve[pos >> 2 & 1023]; e += de; const float y = (s[0] * c[0] + s[1] * c[1] + s[2] * c[2] + s[3] * c[3]) * (1.0f / 16384) * e; *l++ += y * gl; *r++ += y * gr; pos += step; } return pos;
}
#ifdef __ARM_NEON
#include <arm_neon.h>
// The same sum for eight samples at a time. By hand: the compiler's order made every step wait for the one before.
struct Ramp { alignas(16) float v0[4], v1[4], d[4], g[4]; };
static __attribute__((noinline)) uint32_t resample8(const int16_t *buf, uint32_t pos, uint32_t step, int n, const Ramp *k, float *l, float *r)
{
    uint32_t t0, t1, t2, t3;
    __asm__ volatile(
        "vld1.32 {d16-d19}, [%[k] :128]\n vldr d28, [%[k], #32]\n vldr d29, [%[k], #40]\n"
        "1:\n"
        "lsr %[t0], %[pos], #12\n ubfx %[t1], %[pos], #2, #10\n add %[pos], %[pos], %[step]\n add %[t0], %[buf], %[t0], lsl #1\n lsr %[t2], %[pos], #12\n add %[t1], %[cv], %[t1], lsl #3\n ubfx %[t3], %[pos], #2, #10\n vld1.16 {d0}, [%[t0]]\n add %[t2], %[buf], %[t2], lsl #1\n vld1.16 {d1}, [%[t1] :64]\n add %[t3], %[cv], %[t3], lsl #3\n vld1.16 {d2}, [%[t2]]\n add %[pos], %[pos], %[step]\n vld1.16 {d3}, [%[t3] :64]\n"
        "lsr %[t0], %[pos], #12\n ubfx %[t1], %[pos], #2, #10\n add %[pos], %[pos], %[step]\n add %[t0], %[buf], %[t0], lsl #1\n lsr %[t2], %[pos], #12\n add %[t1], %[cv], %[t1], lsl #3\n ubfx %[t3], %[pos], #2, #10\n vld1.16 {d4}, [%[t0]]\n add %[t2], %[buf], %[t2], lsl #1\n vld1.16 {d5}, [%[t1] :64]\n add %[t3], %[cv], %[t3], lsl #3\n vld1.16 {d6}, [%[t2]]\n add %[pos], %[pos], %[step]\n vld1.16 {d7}, [%[t3] :64]\n"
        "lsr %[t0], %[pos], #12\n ubfx %[t1], %[pos], #2, #10\n add %[pos], %[pos], %[step]\n add %[t0], %[buf], %[t0], lsl #1\n lsr %[t2], %[pos], #12\n add %[t1], %[cv], %[t1], lsl #3\n ubfx %[t3], %[pos], #2, #10\n vld1.16 {d8}, [%[t0]]\n add %[t2], %[buf], %[t2], lsl #1\n vld1.16 {d9}, [%[t1] :64]\n add %[t3], %[cv], %[t3], lsl #3\n vld1.16 {d10}, [%[t2]]\n add %[pos], %[pos], %[step]\n vld1.16 {d11}, [%[t3] :64]\n"
        "lsr %[t0], %[pos], #12\n ubfx %[t1], %[pos], #2, #10\n add %[pos], %[pos], %[step]\n add %[t0], %[buf], %[t0], lsl #1\n lsr %[t2], %[pos], #12\n add %[t1], %[cv], %[t1], lsl #3\n ubfx %[t3], %[pos], #2, #10\n vld1.16 {d12}, [%[t0]]\n add %[t2], %[buf], %[t2], lsl #1\n vld1.16 {d13}, [%[t1] :64]\n add %[t3], %[cv], %[t3], lsl #3\n vld1.16 {d14}, [%[t2]]\n add %[pos], %[pos], %[step]\n vld1.16 {d15}, [%[t3] :64]\n"
        "vmull.s16 q0, d0, d1\n vmull.s16 q1, d2, d3\n vmull.s16 q2, d4, d5\n vmull.s16 q3, d6, d7\n vmull.s16 q4, d8, d9\n vmull.s16 q5, d10, d11\n vmull.s16 q6, d12, d13\n vmull.s16 q7, d14, d15\n \n"
        "vpadd.i32 d0, d0, d1\n vpadd.i32 d1, d2, d3\n vpadd.i32 d2, d4, d5\n vpadd.i32 d3, d6, d7\n vpadd.i32 d4, d8, d9\n vpadd.i32 d5, d10, d11\n vpadd.i32 d6, d12, d13\n vpadd.i32 d7, d14, d15\n \n"
        "vld1.32 {d20-d23}, [%[l] :128]\n vpadd.i32 d0, d0, d1\n vpadd.i32 d1, d2, d3\n vpadd.i32 d2, d4, d5\n vpadd.i32 d3, d6, d7\n \n"
        "vld1.32 {d24-d27}, [%[r] :128]\n vcvt.f32.s32 q0, q0, #14\n vcvt.f32.s32 q1, q1, #14\n subs %[n], %[n], #1\n"
        "vmul.f32 q0, q0, q8\n vmul.f32 q1, q1, q9\n vldr d4, [%[k], #48]\n vadd.f32 q8, q8, q14\n vadd.f32 q9, q9, q14\n"
        "vmla.f32 q10, q0, d4[0]\n vmla.f32 q11, q1, d4[0]\n vmla.f32 q12, q0, d4[1]\n vmla.f32 q13, q1, d4[1]\n"
        "vst1.32 {d20-d23}, [%[l] :128]!\n vst1.32 {d24-d27}, [%[r] :128]!\n bne 1b\n"
        : [pos] "+r"(pos), [n] "+r"(n), [l] "+r"(l), [r] "+r"(r), [t0] "=&r"(t0), [t1] "=&r"(t1), [t2] "=&r"(t2), [t3] "=&r"(t3) : [k] "r"(k), [buf] "r"(buf), [cv] "r"(&curve[0][0]), [step] "r"(step)
        : "cc", "memory", "q0", "q1", "q2", "q3", "q4", "q5", "q6", "q7", "q8", "q9", "q10", "q11", "q12", "q13", "q14", "q15");
    return pos;
}
static uint32_t resample(const int16_t *buf, uint32_t pos, uint32_t step, int run, float &e, float de, float gl, float gr, float *l, float *r)
{
    if (run >= 8) { const int n = run >> 3; Ramp k; static const float one[4] = {1, 2, 3, 4}; const float32x4_t d = vdupq_n_f32(de), d4 = vmulq_n_f32(d, 4.0f), v0 = vmlaq_f32(vdupq_n_f32(e), d, vld1q_f32(one)); vst1q_f32(k.v0, v0); vst1q_f32(k.v1, vaddq_f32(v0, d4)); vst1q_f32(k.d, vaddq_f32(d4, d4)); k.g[0] = gl; k.g[1] = gr; pos = resample8(buf, pos, step, n, &k, l, r); l += n * 8; r += n * 8; e += de * (n * 8); run &= 7; }
    return resample1(buf, pos, step, run, e, de, gl, gr, l, r);
}
static void finish(int16_t *out, const float *x0, const float *y0, const float *x1, const float *y1, float a0, float b0, float a1, float b1, int n)
{
    int i = 0; for (; i + 4 <= n; i += 4) { int16x4x2_t o; o.val[0] = vqmovn_s32(vcvtq_s32_f32(vmlaq_n_f32(vmulq_n_f32(vld1q_f32(x0 + i), a0), vld1q_f32(y0 + i), b0))); o.val[1] = vqmovn_s32(vcvtq_s32_f32(vmlaq_n_f32(vmulq_n_f32(vld1q_f32(x1 + i), a1), vld1q_f32(y1 + i), b1))); vst2_s16(out + i * 2, o); }
    for (; i < n; ++i) { out[i * 2] = (int16_t)sat16((int)(x0[i] * a0 + y0[i] * b0)); out[i * 2 + 1] = (int16_t)sat16((int)(x1[i] * a1 + y1[i] * b1)); }
}
void spuCheck()
{ // eight at a time against one at a time, once
    makeCurve(); static int16_t b[80]; alignas(32) static float l0[64], r0[64], l1[64], r1[64]; uint32_t x = 1; float worst = 0; uint64_t t0 = 0, t1 = 0;
    for (int k = 0; k < 2000; ++k) { for (int16_t &v : b) { x = x * 1664525 + 1013904223; v = (int16_t)(x >> 16); } const uint32_t step = 512 + (x >> 8) % 3500, pos = x & 0x1fff; const int run = 32; float e0 = 9000, e1 = 9000; memset(l0, 0, sizeof l0); memset(l1, 0, sizeof l1); memset(r0, 0, sizeof r0); memset(r1, 0, sizeof r1);
        uint64_t t = hostUs(); uint32_t p0 = 0, p1 = 0; for (int q = 0; q < 8; ++q) { e0 = 9000; p0 = resample1(b, pos, step, run, e0, 3.5f, 3e-5f, 2e-5f, l0, r0); } t0 += hostUs() - t; t = hostUs(); for (int q = 0; q < 8; ++q) { e1 = 9000; p1 = resample(b, pos, step, run, e1, 3.5f, 3e-5f, 2e-5f, l1, r1); } t1 += hostUs() - t; if (p0 != p1) worst = 1e9f; for (int i = 0; i < 64; ++i) worst = std::max(worst, std::max(std::abs(l0[i] - l1[i]), std::abs(r0[i] - r1[i])) / 8); }
    hostLog("sound mixer check: largest difference %.4f of a 16-bit step; one by one %u us, eight at a time %u us", worst, (unsigned)t0, (unsigned)t1);
}
#else
#define resample resample1
static void finish(int16_t *out, const float *x0, const float *y0, const float *x1, const float *y1, float a0, float b0, float a1, float b1, int n) { for (int i = 0; i < n; ++i) { out[i * 2] = (int16_t)sat16((int)(x0[i] * a0 + y0[i] * b0)); out[i * 2 + 1] = (int16_t)sat16((int)(x1[i] * a1 + y1[i] * b1)); } }
void spuCheck() {}
#endif
void spuMix(int16_t *out, int n)
{
    const uint64_t t = hostUs(); alignas(32) static float mix[2][2][1024]; static int16_t line[31 + 28 * 150]; if (!curveMade) makeCurve(); for (auto &c : mix) for (auto &s : c) memset(s, 0, n * sizeof(float)); uint32_t act = 0;
    { Lock l; for (int c = 0; c < 2; ++c) for (int k = 0; k < 24; ++k)
    {
        Voice &v = V[c][k]; if (!v.phase) continue; ++act; const float gl = v.volL * (1.0f / 32768 / 32768), gr = v.volR * (1.0f / 32768 / 32768); const uint32_t step = std::min(v.pitch, 0x3fffu);
        // first unpack all that these n samples need, one block after the other
        const int need = (int)((v.pos + step * (n - 1)) >> 12) / 28; int got = 0, stop = n; const uint64_t u0 = hostUs(); memcpy(line, v.buf, sizeof v.buf);
        while (got < need) { ++got; if (!decode(v, c, k, line + 3 + got * 28)) { const uint32_t edge = (uint32_t)got * 28 << 12; stop = v.pos >= edge ? 0 : (int)((edge - v.pos + step - 1) / step); break; } }
        spu_unpack += (uint32_t)(hostUs() - u0); spu_blocks += got;
        uint32_t pos = v.pos;
        for (int i = 0, m; i < n && v.phase; i += m)
        { // volume moves in steps of 32 samples, smoothed in between
            m = std::min(32, n - i); const float e0 = v.env; envStep(v, m); if (v.env == (int)e0) { while (i + m < n && v.phase) { const struct { int32_t env; uint32_t envCount; } was = {v.env, v.envCount}; const int x = std::min(32, n - i - m), ph = v.phase; envStep(v, x); if (v.env == was.env && v.phase == ph) { m += x; continue; } v.env = was.env; v.envCount = was.envCount; v.phase = ph; break; } } /* a steady voice goes in one piece */ if (!v.phase) break; const float de = (v.env - e0) / m; float e = e0;
            const int run = std::min(m, stop - i); if (!(v.volL | v.volR) || (!v.env && e0 == 0)) pos += step * run; /* not to be heard */ else pos = resample(line, pos, step, run, e, de, gl, gr, mix[c][0] + i, mix[c][1] + i); if (stop < i + m) { v.phase = 0; v.env = 0; }
        }
        memcpy(v.buf, line + got * 28, sizeof v.buf); v.pos = pos - ((uint32_t)got * 28 << 12);
    } }
    const float q = 1.0f / 32768; finish(out, mix[0][0], mix[1][0], mix[0][1], mix[1][1], vol(master[0][0]) * q, vol(master[1][0]) * q, vol(master[0][1]) * q, vol(master[1][1]) * q, n);
    vidMix(out, n); spu_active = act; spu_sum += act; ++spu_mixes; spu_top = std::max(spu_top, act); spu_us += hostUs() - t;
}
void spuSetParam(uint32_t r, uint32_t v)
{
    Lock l; const int c = r & 1, k = r >> 1 & 31, w = r >> 8; if (w < 5 && !(r & 0x80)) { if (k > 23) return; Voice &x = V[c][k]; switch (w) { case 0: x.volL = vol(v); break; case 1: x.volR = vol(v); break; case 2: x.pitch = v & 0x3fff; break; case 3: x.adsr1 = v; break; case 4: x.adsr2 = v; break; } }
    else if (w == 0x09 && (r & 0x80)) master[c][0] = v; else if (w == 0x0a && (r & 0x80)) master[c][1] = v;
}
uint32_t spuGetParam(uint32_t r) { const int c = r & 1, k = r >> 1 & 31; if (k > 23) return 0; const Voice &x = V[c][k]; switch (r >> 8) { case 2: return x.pitch; case 3: return x.adsr1; case 4: return x.adsr2; case 5: return x.env; } return 0; }
void spuSetSwitch(uint32_t r, uint32_t m)
{
    Lock l; const int c = r & 1; for (int k = 0; k < 24; ++k) if (m >> k & 1) { Voice &v = V[c][k]; if ((r >> 8) == 0x15) { v.nax = v.ssa & 0x1ffff0; v.lsa = v.nax; v.loopSet = false; v.phase = 1; v.env = 0; v.envCount = 0; v.s1 = v.s2 = 0; memset(v.buf, 0, sizeof v.buf); v.pos = 28 << 12; endx[c] &= ~(1u << k); } else if ((r >> 8) == 0x16) { if (v.phase) v.phase = 4; } else if ((r >> 8) == 0x17) endx[c] = 0; }
}
uint32_t spuGetSwitch(uint32_t r) { return (r >> 8) == 0x17 ? endx[r & 1] : 0; }
void spuSetAddr(uint32_t r, uint32_t a) { Lock l; const int c = r & 1, k = r >> 1 & 31; if (k > 23) return; Voice &v = V[c][k]; if ((r >> 8) == 0x20) v.ssa = a & 0x1ffff0; else if ((r >> 8) == 0x21) { v.lsa = a & 0x1ffff0; v.loopSet = true; } }
uint32_t spuGetAddr(uint32_t r) { const int c = r & 1, k = r >> 1 & 31; if (k > 23) return 0; const Voice &v = V[c][k]; return (r >> 8) == 0x20 ? v.ssa : (r >> 8) == 0x21 ? v.lsa : v.nax; }
void spuWrite(uint32_t a, const uint8_t *d, uint32_t n) { a &= 0x1fffff; n = std::min<uint32_t>(n, sizeof mem - a); memcpy(mem + a, d, n); }
