// Hand-written versions of routines the translator leaves out. LEAN(x) here defines native_x.
#include "lean.h"
#undef LEAN
#define LEAN(a) extern "C" void native_##a(LP)
#include <cstdio>
#include <cmath>
#include <initializer_list>
#include <cstdlib>
#define A(i) ((uint32_t)LO(i))
#define P(i) (ram + (A(i) & 0x1ffffff))
#define FP(i) ((float *)P(i))
LEAN(11a860) { LO(2) = 0; } // interrupts are not modelled here
// Triangle visibility: 0x80 if any corner distance is negative, 0x40 if any is zero. Early out when all are inside.
LEAN(140ac0)
{
    const V4F a = VLD_(P(4)), b = VLD_(P(5)), c = VLD_(P(6)); const V4F lo = VMIN(VMIN(a, b), c), hi = VMAX(VMAX(a, b), c);
    if (L_LIKELY(VGET(lo, 0) > 0.0f && VGET(lo, 1) > 0.0f && VGET(lo, 3) > 0.0f && VGET(hi, 0) < 4104.6875f && VGET(hi, 1) < 4104.6875f)) { LO(2) = 0; return; }
    uint32_t r = 0; for (int k = 4; k < 7; ++k) { const float *p = FP(k); for (float d : {p[0], p[1], p[3], 4104.6875f - p[0], 4104.6875f - p[1]}) r |= (d < 0 ? 0x80u : 0u) | (d == 0 ? 0x40u : 0u); }
    LO(2) = r;
}
static void rot(LP, int axis)
{
    const float ang = FR(12); const float *src = FP(5); float *dst = FP(4); /* the sine routines reuse the argument registers for big angles */ lean_11e468(ram, ctx); const float cs = FR(0); FR(12) = ang; lean_11e6b8(ram, ctx); const float sn = FR(0);
#ifdef LEAN_PLAYER
    { static int c; if (c < 20 && (fabsf(cs - cosf(ang)) > 1e-4f || fabsf(sn - sinf(ang)) > 1e-4f)) { ++c; fprintf(stderr, "sine check: angle %f gives %f %f\n", ang, cs, sn); } }
#endif
    const int i = axis == 0 ? 1 : 0, j = axis == 2 ? 1 : 2; const float s = axis == 1 ? -sn : sn; float o[16];
    for (int r = 0; r < 4; ++r) { const float x = src[r * 4 + i], y = src[r * 4 + j]; for (int k = 0; k < 4; ++k) o[r * 4 + k] = src[r * 4 + k]; o[r * 4 + i] = x * cs + y * -s; o[r * 4 + j] = x * s + y * cs; }
    memcpy(dst, o, 64); LO(2) = 0;
}
LEAN(104f38) { rot(ram, ctx, 0); }
LEAN(104fe0) { rot(ram, ctx, 1); }
LEAN(104e90) { rot(ram, ctx, 2); }
void rtWrite(uint32_t to, uint32_t n, uint32_t ra); // may have to wait for the drawing
LEAN(129c80) { rtWrite(A(4), A(6), A(31)); memcpy(P(4), P(5), A(6)); LO(2) = LO(4); }
LEAN(129d30) { memmove(P(4), P(5), A(6)); LO(2) = LO(4); }
LEAN(129e38) { rtWrite(A(4), A(6), A(31)); memset(P(4), (int)A(5), A(6)); LO(2) = LO(4); }
LEAN(129be8) { LO(2) = (int64_t)memcmp(P(4), P(5), A(6)); }
LEAN(12b8a8) { LO(2) = (int64_t)strcmp((char *)P(4), (char *)P(5)); }
LEAN(12b9f0) { strcpy((char *)P(4), (char *)P(5)); LO(2) = LO(4); }
LEAN(12bb08) { LO(2) = strlen((char *)P(4)); }
LEAN(12bc40) { strncpy((char *)P(4), (char *)P(5), A(6)); LO(2) = LO(4); }
LEAN(12b778) { strcat((char *)P(4), (char *)P(5)); LO(2) = LO(4); }
LEAN(129b08) { const uint8_t *s = P(4), *e = (const uint8_t *)memchr(s, (int)A(5) & 255, A(6)); LO(2) = e ? A(4) + (uint32_t)(e - s) : 0; }
LEAN(12b500) // sprintf with integer and string arguments
{
    char *d = (char *)P(4); const char *f = (const char *)P(5); char *s = d; int n = 6;
    while (*f)
    {
        if (*f != '%') { *d++ = *f++; continue; }
        char spec[16]; int k = 0; spec[k++] = *f++; do spec[k++] = *f++; while (*f && !strchr("diuxXcs%", spec[k - 1]) && k < 14); spec[k] = 0; const char t = spec[k - 1];
        if (t == '%') *d++ = '%'; else if (t == 's') d += sprintf(d, spec, (char *)ram + ((uint32_t)LO(n++) & 0x1ffffff)); else d += sprintf(d, spec, (int)LO(n++));
    }
    *d = 0; LO(2) = d - s;
}
// Unpacking of compressed files (.lzp): a 1 KB look-back window that starts out as zeros, write position 958. The window is always the last 1 KB written, so copies come straight from the output.
LEAN(180230)
{
    const uint8_t *s = P(4); uint8_t *d = P(5), *const o = d; int32_t n = (int32_t)A(6) + 2; uint32_t f = 0;
    for (;; f >>= 1) {
        if (!(f & 0x100)) { f = *s++ | 0xff00; --n; }
        if (!(f & 1)) { const uint8_t c = *s++; if (--n <= 0) break; *d++ = c; }
        else {
            const uint32_t a = s[0], b = s[1]; s += 2; n -= 2; if (n <= 0) break;
            uint32_t l = (b & 63) + 3; const uint32_t at = a | (b & 0xc0) << 2, done = (uint32_t)(d - o); uint32_t back = (958 + done - at) & 1023; if (!back) back = 1024;
            uint32_t k = done; while (l && back > k) { *d++ = 0; --l; ++k; } // before the start of the output: zeros
            const uint8_t *m = d - back;
            if (back >= 8) { for (; l >= 8; l -= 8, d += 8, m += 8) { uint64_t v; memcpy(&v, m, 8); memcpy(d, &v, 8); } }
            while (l--) *d++ = *m++;
        }
    }
    LO(2) = (uint32_t)(d - o);
}
