// PS2 Graphics Synthesizer front end: reads the GIF stream, keeps local memory, builds batched triangle lists.
#include "rt.h"
#include "gs.h"
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <vector>
// ---- registers ----
static struct { uint64_t tex0[2], clamp[2], tex1[2], xyoff[2], scissor[2], alpha[2], test[2], frame[2], zbuf[2], fba[2], prim, prmode, prmodecont = 1, texa, fogcol, pabe, colclamp = 1, bitblt, trxpos, trxreg, trxdir, dispfb[2], display[2], pmode; } R;
static uint32_t c_rgba = 0x80808080; static float c_q = 1, c_s = 0, c_t = 0; static uint32_t c_uv = 0, c_fog = 255; static GsVtx vq[4] __attribute__((aligned(16))); static int vn = 0;
static GsVtx tbufv[12288 + 8] __attribute__((aligned(16))); static uint32_t tn = 0; /* triangles waiting to be drawn */ static GsState cur; static bool curLines = false;
static uint64_t effPrim() { return (R.prmodecont & 1) ? R.prim : ((R.prim & 7) | (R.prmode & ~7ull)); }
unsigned gs_draws, gs_tris, gs_uploads, gs_huge; 
static void flush() { if (!tn) return; ++gs_draws; const uint32_t n = tn; tn = 0; if (curLines) beLines(cur, tbufv, n); else { gs_tris += n / 3; beDraw(cur, tbufv, n); } }
static void makeState(GsState &s)
{
    const uint64_t p = effPrim(); const int c = (p >> 9) & 1; memset(&s, 0, sizeof s);
    const bool tme = (p >> 4) & 1, abe = (p >> 6) & 1;
    if (tme) { s.tex0 = R.tex0[c]; s.clamp = R.clamp[c]; s.tex1 = R.tex1[c]; s.texa = (uint32_t)(R.texa & 0xff) | (uint32_t)((R.texa >> 32) & 0xff) << 8 | (uint32_t)((R.texa >> 15) & 1) << 16; }
    if (abe) s.alpha = R.alpha[c]; s.test = R.test[c]; s.frame = R.frame[c]; s.zbuf = R.zbuf[c]; s.scissor = R.scissor[c];
    s.flags = (tme ? 1 : 0) | ((p >> 5) & 1 ? 2 : 0) | (abe ? 4 : 0) | ((p >> 8) & 1 ? 8 : 0) | (R.fba[c] & 1 ? 32 : 0) | (abe && (R.pabe & 1) ? 64 : 0); if (s.flags & 2) s.fogcol = (uint32_t)R.fogcol;
}
static bool dirty = true; bool gs_bad; // set when the stream asks for a picture format that does not exist: the list is damaged
static bool goodPsm(uint32_t p) { static const uint64_t ok = 1ull << 0 | 1ull << 1 | 1ull << 2 | 1ull << 10 | 1ull << 0x13 | 1ull << 0x14 | 1ull << 0x1b | 1ull << 0x24 | 1ull << 0x2c | 1ull << 0x30 | 1ull << 0x31 | 1ull << 0x32 | 1ull << 0x3a; return ok >> p & 1; }
static void ready(bool line) { if (dirty || line != curLines) { GsState s; makeState(s); if ((s.flags & 1) && (!s.tex0 || !goodPsm(s.tex0 >> 20 & 63))) { gs_bad = true; } if (line != curLines || memcmp(&s, &cur, sizeof s)) { flush(); cur = s; curLines = line; } dirty = false; } if (tn + 6 > 12288) flush(); }
static void emit(const GsVtx *v, int n, bool line) { ready(line); memcpy(tbufv + tn, v, n * sizeof(GsVtx)); tn += n; }
// What stays the same from one corner point to the next, worked out only when a register changes.
static struct { int type, need, ox, oy; bool flat, uv; float x0, x1, y0, y1; } K; static bool kDirty = true;
static void setupK() { const uint64_t p = effPrim(); const int c = (p >> 9) & 1; static const int need[8] = {1, 2, 2, 3, 3, 3, 2, 99}; K.type = p & 7; K.need = need[K.type]; K.flat = !((p >> 3) & 1); K.uv = (p >> 8) & 1; K.ox = R.xyoff[c] & 0xffff; K.oy = (R.xyoff[c] >> 32) & 0xfff0; const uint64_t q = R.scissor[c]; K.x0 = q & 0x7ff; K.x1 = (q >> 16 & 0x7ff) + 1; K.y0 = q >> 32 & 0x7ff; K.y1 = (q >> 48 & 0x7ff) + 1; kDirty = false; }
#ifdef __ARM_NEON
#include <arm_neon.h>
static inline void copyV(GsVtx *d, const GsVtx *s) { const uint32x4_t a = vld1q_u32((const uint32_t *)s), b = vld1q_u32((const uint32_t *)s + 4); vst1q_u32((uint32_t *)d, a); vst1q_u32((uint32_t *)d + 4, b); }
static inline void fillV(GsVtx &v, uint32_t x, uint32_t y, uint32_t z)
{
    const int32x2_t i = vsub_s32(vset_lane_s32(y & 0xffff, vdup_n_s32(x & 0xffff), 1), vset_lane_s32(K.oy, vdup_n_s32(K.ox), 1)); vst1_f32(&v.x, vcvt_n_f32_s32(i, 4)); vst1_lane_f32(&v.z, vcvt_n_f32_u32(vdup_n_u32(z > 0xffffffu ? 0xffffffu : z), 24), 0);
}
#else
static inline void copyV(GsVtx *d, const GsVtx *s) { memcpy(d, s, sizeof *d); }
static inline void fillV(GsVtx &v, uint32_t x, uint32_t y, uint32_t z) { v.x = ((int)(x & 0xffff) - K.ox) * (1.0f / 16); v.y = ((int)(y & 0xffff) - K.oy) * (1.0f / 16); v.z = (float)(z > 0xffffffu ? 0xffffffu : z) * (1.0f / 16777216.0f); }
#endif

unsigned gs_back; // pieces with a corner put back that still touch the screen
static bool upright(const GsVtx &a, const GsVtx &b, const GsVtx &c) { return (a.x == b.x || a.x == c.x || b.x == c.x) && (a.y == b.y || a.y == c.y || b.y == c.y); }
// Brings three places on a ring of 4096 as close together as they really are: the one behind the widest gap moves round.
static void unwrap(float GsVtx::*m, GsVtx *v)
{
    int o[3] = {0, 1, 2}; for (int p = 0; p < 2; ++p) for (int q = 0; q < 2; ++q) if (v[o[q]].*m > v[o[q + 1]].*m) std::swap(o[q], o[q + 1]);
    const float g1 = v[o[1]].*m - v[o[0]].*m, g2 = v[o[2]].*m - v[o[1]].*m, g0 = 4096 - g1 - g2; // the gap across the edge
    if (g0 >= g1 && g0 >= g2) return; if (g1 >= g2) v[o[0]].*m += 4096; else v[o[2]].*m -= 4096;
}
static inline void tri(bool flat, uint32_t rgba)
{
    const GsVtx &a = vq[0], &b = vq[1], &c = vq[2]; // completely outside the visible window: nothing to draw
    if ((a.x < K.x0 && b.x < K.x0 && c.x < K.x0) || (a.x > K.x1 && b.x > K.x1 && c.x > K.x1) || (a.y < K.y0 && b.y < K.y0 && c.y < K.y0) || (a.y > K.y1 && b.y > K.y1 && c.y > K.y1)) return;
    // The drawing range is 4096 points. A corner beyond it comes back in on the far side, and the piece (rope, cage) would be drawn straight across the screen.
    // No such piece is really larger than half the range, so a corner further away than that is put back where it belongs. Upright boxes are left alone: a zooming menu box may be that large.
    GsVtx fix[3]; const float w = std::max(a.x, std::max(b.x, c.x)) - std::min(a.x, std::min(b.x, c.x)), h = std::max(a.y, std::max(b.y, c.y)) - std::min(a.y, std::min(b.y, c.y)); const GsVtx *pa = &a, *pb = &b, *pc = &c;
    if (__builtin_expect(w > 2048 || h > 2048, 0) && !upright(a, b, c))
    {
        for (int k = 0; k < 3; ++k) fix[k] = vq[k]; unwrap(&GsVtx::x, fix); unwrap(&GsVtx::y, fix); ++gs_huge; pa = fix; pb = fix + 1; pc = fix + 2;
        auto out = [&](float GsVtx::*m, float lo, float hi) { return (fix[0].*m < lo && fix[1].*m < lo && fix[2].*m < lo) || (fix[0].*m > hi && fix[1].*m > hi && fix[2].*m > hi); }; if (out(&GsVtx::x, K.x0, K.x1) || out(&GsVtx::y, K.y0, K.y1)) return;
        const float w2 = std::max(fix[0].x, std::max(fix[1].x, fix[2].x)) - std::min(fix[0].x, std::min(fix[1].x, fix[2].x)), h2 = std::max(fix[0].y, std::max(fix[1].y, fix[2].y)) - std::min(fix[0].y, std::min(fix[1].y, fix[2].y)); ++gs_back;
        static int c1; if (c1++ < 12) hostLog("piece put back: %.0f x %.0f is %.0f x %.0f: (%.0f,%.0f) (%.0f,%.0f) (%.0f,%.0f)", w, h, w2, h2, fix[0].x, fix[0].y, fix[1].x, fix[1].y, fix[2].x, fix[2].y); if (w2 > 2048 || h2 > 2048) return;
    }
    if (dirty || curLines || tn + 6 > 12288) ready(false); GsVtx *o = tbufv + tn; copyV(o, pa); copyV(o + 1, pb); copyV(o + 2, pc); if (flat) o[0].rgba = o[1].rgba = o[2].rgba = rgba; tn += 3;
}
static void kick(uint32_t x, uint32_t y, uint32_t z, bool draw)
{
    if (kDirty) setupK(); const int type = K.type; if (vn >= 3) vn = 2; GsVtx &v = vq[vn]; fillV(v, x, y, z);
    if (K.uv) { v.s = (c_uv & 0x3fff) * (1.0f / 16); v.t = ((c_uv >> 16) & 0x3fff) * (1.0f / 16); v.q = 1; } else { v.s = c_s; v.t = c_t; v.q = c_q; } v.rgba = c_rgba; v.fog = c_fog * (1.0f / 255); if (++vn < K.need) return;
    if (type >= 3 && type <= 5)
    { // triangles, strips and fans; in a strip the new point replaces the oldest one, the order of the three does not matter here
        if (draw) tri(K.flat, v.rgba); if (type == 3) vn = 0; else { if (type == 4) copyV(&vq[0], &vq[1]); copyV(&vq[1], &vq[2]); vn = 2; } return;
    }
    const bool flat = K.flat; GsVtx t[6];
    switch (type)
    {
    case 0: vn = 0; if (draw) { t[0] = v; t[1] = v; t[1].x += 1; emit(t, 2, true); } break;
    case 1: vn = 0; if (draw) { t[0] = vq[0]; t[1] = vq[1]; if (flat) t[0].rgba = t[1].rgba; if (std::fabs(t[0].x - t[1].x) <= 2048 && std::fabs(t[0].y - t[1].y) <= 2048) emit(t, 2, true); /* otherwise one end has wrapped round */ } break;
    case 2: if (draw) { t[0] = vq[0]; t[1] = vq[1]; if (flat) t[0].rgba = t[1].rgba; if (std::fabs(t[0].x - t[1].x) <= 2048 && std::fabs(t[0].y - t[1].y) <= 2048) emit(t, 2, true); /* otherwise one end has wrapped round */ } vq[0] = vq[1]; vn = 1; break;
    case 6:
        vn = 0; if (draw) { const GsVtx &a = vq[0], &b = vq[1]; GsVtx q[4] = {b, b, b, b}; q[0].x = a.x; q[0].y = a.y; q[1].y = a.y; q[2].x = a.x; // corners: 0 top-left 1 top-right 2 bottom-left 3 bottom-right
            float sa = a.s, ta = a.t; if (!K.uv) { const float k = a.q != 0 ? b.q / a.q : 1; sa *= k; ta *= k; } q[0].s = q[2].s = sa; q[0].t = q[1].t = ta; t[0] = q[0]; t[1] = q[1]; t[2] = q[2]; t[3] = q[2]; t[4] = q[1]; t[5] = q[3]; emit(t, 6, false); } break;
    }
}
// ---- transfers ----
static struct { bool on; uint32_t bp, bw, psm; int x0, y0, w, h, x, y; uint8_t part[16]; int np; } T;
static int bpp(uint32_t psm) { switch (psm) { case 0: case 0x30: return 32; case 1: case 0x31: return 24; case 2: case 0xa: case 0x32: case 0x3a: return 16; case 0x13: case 0x1b: return 8; case 0x14: case 0x24: case 0x2c: return 4; } return 32; }
static uint8_t *t_dst; static size_t t_left;
static void imageData(const uint8_t *d, size_t n)
{
    if (!T.on) return; if (n > t_left) n = t_left; if (!t_dst) { if (n == t_left) { T.on = false; ++gs_uploads; beUploadWhole(T.bp, T.bw, T.psm, T.x0, T.y0, T.w, T.h, d, n); return; } t_dst = beUploadBegin(T.bp, T.bw, T.psm, T.x0, T.y0, T.w, T.h, t_left); if (!t_dst) { T.on = false; return; } }
    memcpy(t_dst, d, n); t_dst += n; t_left -= n; if (!t_left) { T.on = false; ++gs_uploads; beUploadEnd(); } }
static void trxStart()
{
    flush(); const uint32_t dir = R.trxdir & 3; const uint32_t dbp = (R.bitblt >> 32) & 0x3fff, dbw = (R.bitblt >> 48) & 0x3f, dpsm = (R.bitblt >> 56) & 0x3f; const int w = R.trxreg & 0xfff, h = (R.trxreg >> 32) & 0xfff, dx = (R.trxpos >> 32) & 0x7ff, dy = (R.trxpos >> 48) & 0x7ff;
    if (dir == 0) { T = {}; T.on = w && h; T.bp = dbp; T.bw = dbw; T.psm = dpsm; T.x0 = T.x = dx; T.y0 = T.y = dy; T.w = w; T.h = h; if (T.on) { t_left = ((size_t)w * h * bpp(dpsm) + 7) / 8; t_dst = nullptr; } }
    else if (dir == 2) beCopy(R.bitblt & 0x3fff, (R.bitblt >> 16) & 0x3f, (R.bitblt >> 24) & 0x3f, dbp, dbw, dpsm, R.trxpos & 0x7ff, (R.trxpos >> 16) & 0x7ff, dx, dy, w, h);
}
static inline float f32(uint32_t v) { v &= ~0u; float f; memcpy(&f, &v, 4); return f; }
#define SET(r, v) do { if (r != (v)) { r = (v); dirty = true; } } while (0)
static void reg(uint32_t a, uint64_t v)
{
    switch (a)
    {
    case 0x00: if ((R.prim ^ v) & ~7ull) dirty = true; if (R.prim != (v & 0x7ff)) kDirty = true; R.prim = v & 0x7ff; vn = 0; break; case 0x01: c_rgba = (uint32_t)v; c_q = f32(v >> 32); break; case 0x02: c_s = f32(v); c_t = f32(v >> 32); break; case 0x03: c_uv = (uint32_t)v; break;
    case 0x04: c_fog = (v >> 56) & 255; kick(v & 0xffff, (v >> 16) & 0xffff, (v >> 32) & 0xffffff, true); break; case 0x05: kick(v & 0xffff, (v >> 16) & 0xffff, v >> 32, true); break;
    case 0x0c: c_fog = (v >> 56) & 255; kick(v & 0xffff, (v >> 16) & 0xffff, (v >> 32) & 0xffffff, false); break; case 0x0d: kick(v & 0xffff, (v >> 16) & 0xffff, v >> 32, false); break;
    case 0x06: case 0x07: SET(R.tex0[a - 6], v); break; case 0x08: case 0x09: SET(R.clamp[a - 8], v); break; case 0x0a: c_fog = (v >> 56) & 255; break; case 0x14: case 0x15: SET(R.tex1[a - 0x14], v); break;
    case 0x16: case 0x17: { const uint64_t m = 0xffffffe003f00000ull; SET(R.tex0[a - 0x16], ((R.tex0[a - 0x16] & ~m) | (v & m))); break; } // TEX2 changes format and palette only
    case 0x18: case 0x19: R.xyoff[a - 0x18] = v; kDirty = true; break; case 0x1a: SET(R.prmodecont, v); kDirty = true; break; case 0x1b: SET(R.prmode, v); kDirty = true; break; case 0x3b: SET(R.texa, v); break; case 0x3d: SET(R.fogcol, v); break; case 0x3f: break;
    case 0x40: case 0x41: SET(R.scissor[a - 0x40], v); kDirty = true; break; case 0x42: case 0x43: SET(R.alpha[a - 0x42], v); break; case 0x46: SET(R.colclamp, v); break; case 0x47: case 0x48: SET(R.test[a - 0x47], v); break; case 0x49: SET(R.pabe, v); break; case 0x4a: case 0x4b: SET(R.fba[a - 0x4a], v); break;
    case 0x4c: case 0x4d: SET(R.frame[a - 0x4c], v); break; case 0x4e: case 0x4f: SET(R.zbuf[a - 0x4e], v); break; case 0x50: R.bitblt = v; break; case 0x51: R.trxpos = v; break; case 0x52: R.trxreg = v; break; case 0x53: R.trxdir = v; trxStart(); break; case 0x54: imageData((const uint8_t *)&v, 8); break;
    }
}
// ---- GIF stream ----
static struct { uint32_t nloop, nreg, flg, i; uint64_t regs; bool active, half; } G;
bool gsMid() { return G.active; } // a packet is still incomplete
void gsReset() { G.active = false; T.on = false; vn = 0; tn = 0; gs_bad = false; }
void gsPacket(const uint8_t *d, uint32_t q)
{
    if (!q) { flush(); return; }
    while (q)
    {
        const uint64_t *w = (const uint64_t *)d;
        if (!G.active)
        {
            G.nloop = w[0] & 0x7fff; G.flg = (w[0] >> 58) & 3; G.nreg = (w[0] >> 60) & 15; if (!G.nreg) G.nreg = 16; G.regs = w[1]; G.i = 0; if (G.flg == 0 && ((w[0] >> 46) & 1) && G.nloop) reg(0, (w[0] >> 47) & 0x7ff); G.active = G.nloop != 0; d += 16; --q; continue;
        }
        if (G.flg >= 2) { const uint32_t n = std::min(q, G.nloop); imageData(d, (size_t)n * 16); d += n * 16; q -= n; G.nloop -= n; if (!G.nloop) G.active = false; continue; }
        if (G.flg == 1)
        {
            for (int k = 0; k < 2 && G.nloop; ++k) { reg((G.regs >> (G.i * 4)) & 15, w[k]); if (++G.i == G.nreg) { G.i = 0; --G.nloop; } }
            if (!G.nloop) G.active = false; d += 16; --q; continue;
        }
        if (G.i == 0 && G.nreg == 3 && ((G.regs & 0xfff) == 0x412 || (G.regs & 0xfff) == 0x512) && q >= 3)
        { // by far the most common layout: texture position, colour, corner
            const bool fog = (G.regs & 0xf00) == 0x400; uint32_t n = std::min(q / 3, G.nloop); q -= n * 3; G.nloop -= n;
            for (; n; --n, d += 48) { const uint32_t *u = (const uint32_t *)d; __builtin_prefetch(d + 256); c_s = f32(u[0]); c_t = f32(u[1]); c_q = f32(u[2]); c_rgba = (u[4] & 255) | (u[5] & 255) << 8 | (u[6] & 255) << 16 | (u[7] & 255) << 24; if (fog) { c_fog = (u[11] >> 4) & 255; kick(u[8], u[9], (u[10] >> 4) & 0xffffff, !(u[11] >> 15 & 1)); } else kick(u[8], u[9], u[10], !(u[11] >> 15 & 1)); }
            if (!G.nloop) { G.active = false; continue; } if (!q) break;
        }
        while (q && G.nloop)
        {
            const uint32_t *u = (const uint32_t *)d; const uint32_t r = (G.regs >> (G.i * 4)) & 15;
            switch (r)
            {
            case 0: reg(0, u[0] & 0x7ff); break; case 1: c_rgba = (u[0] & 255) | (u[1] & 255) << 8 | (u[2] & 255) << 16 | (u[3] & 255) << 24; break; case 2: c_s = f32(u[0]); c_t = f32(u[1]); c_q = f32(u[2]); break; case 3: c_uv = (u[0] & 0x3fff) | (u[1] & 0x3fff) << 16; break;
            case 4: c_fog = (u[3] >> 4) & 255; kick(u[0], u[1], (u[2] >> 4) & 0xffffff, !(u[3] >> 15 & 1)); break; case 5: kick(u[0], u[1], u[2], !(u[3] >> 15 & 1)); break; case 10: c_fog = (u[3] >> 4) & 255; break; case 14: reg(u[2] & 0xff, *(const uint64_t *)d); break; case 15: break; default: reg(r, *(const uint64_t *)d); break;
            }
            d += 16; --q; if (++G.i == G.nreg) { G.i = 0; --G.nloop; }
        }
        if (!G.nloop) G.active = false;
    }
}
void gsPriv(uint32_t a, uint64_t v)
{
    if (a == 0x12000070) R.dispfb[0] = v; else if (a == 0x12000080) R.display[0] = v; else if (a == 0x12000090) R.dispfb[1] = v; else if (a == 0x120000a0) R.display[1] = v; else if (a == 0x12000000) R.pmode = v;
    if (a == 0x12000090) { flush(); beFlip(v, R.display[1]); } // the game shows its picture on circuit 2
}
void gsFlip() {}
