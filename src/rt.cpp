#include "spu.h"
#include "video.h"
// Fire Pro Wrestling Returns: replacement for the PS2 system software the game calls.
// One guest thread runs at a time; switches happen only at kernel calls, by PS2 priority.
#include "rt.h"
#undef LEAN
#define LEAN(a) static void body_##a(LP); extern "C" void native_##a(LP) { KGuard k(ctx); body_##a(ram, ctx); } static void body_##a(LP)
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <initializer_list>
#include <map>
#include <csetjmp>
#include <mutex>
#include <vector>
#define A(i) ((uint32_t)LO(i))
#define P(i) (ram + (A(i) & 0x1ffffff))
#define FP(i) ((float *)P(i))
#define RETV(v) do { LO(2) = (uint64_t)(int64_t)(int32_t)(v); return; } while (0)
static inline uint32_t &G32(uint32_t a) { return *(a_u32 *)(g_ram + (a & 0x1ffffff)); }
uint8_t *g_ram, *g_spad; std::atomic<uint32_t> g_vsyncs{0};
static const uint32_t GP = 0x35DF70, BSS0 = 0x355F80, BSS1 = 0x38D680, HEAP_END = 0x1FE0000;

#define X(a) extern "C" void lean_##a(LP);
#include "gen/lean_table.inc"
#undef X
// ---- function lookup and traps ----
std::atomic<uint64_t> rt_idleUs{0};
static LeanFn g_tab[0x100000];
static std::map<uint32_t, unsigned> g_missing; static uint32_t g_lastRa();
extern "C" void leanMissing(uint32_t pc) { if (!g_missing[pc]++) hostLog("missing %x (last ra %x)", pc, g_lastRa()); }
static uint32_t t_missPc; static void missFn(uint8_t *, LeanCtx *ctx) { static int c; if (t_missPc < 0x100000 && c++ < 20) hostLog("call to bad address %x from %x", t_missPc, (uint32_t)ctx->lo[31]); leanMissing(t_missPc); ctx->lo[2] = 0; }
extern "C" LeanFn leanLookup(uint32_t pc) { LeanFn f = pc < 0x400000u ? g_tab[pc >> 2] : nullptr; if (L_LIKELY(f != nullptr)) return f; t_missPc = pc; return missFn; }

// ---- hardware registers ----
static uint32_t g_hw[0x4000]; static uint64_t g_t0Base;
static uint32_t phys(uint32_t a) { return a & 0x1fffffff; }
static uint8_t *dmaPtr(uint32_t a) { return (a & 0x80000000u) ? g_spad + (a & 0x3ff0) : g_ram + (a & 0x1fffff0); }
// Drawing runs on its own core. A job is one chain of drawing data or one write to a display register, handled in order; the game waits
// for it exactly where it waited for the PS2's own transfer to finish (reading or writing the transfer registers).
extern bool gs_bad; bool gsMid(); void gsReset(); static void snapDraw(uint32_t); static uint32_t g_bigTo, g_bigN, g_bigRa, g_bigC, g_rdTo, g_rdN, g_mode, g_modeFor; void rtBigWrite(uint32_t to, uint32_t n, uint32_t ra);
struct GsJob { uint32_t kind, a; uint64_t v; uint32_t qwc, madr, tadr, asr[2]; uint32_t sm = 0; }; static GsJob g_jobs[256]; static std::atomic<uint32_t> g_jobIn{0}, g_jobOut{0}; static std::atomic<bool> g_gsWaiting{false}; std::atomic<uint64_t> rt_gsBusy{0}, rt_gsWait{0};
static HostSem &gsGo() { static HostSem s; return s; } static HostSem &gsIdle() { static HostSem s; return s; }
// Waits for the drawing that has been sent so far, not for the queue to be empty: on a heavy menu the next list always follows before a less important thread gets to look,
// and that thread (copying the movie's data) then waited for ever, with the music and the loading behind it.
static void gsSync() { const uint32_t to = g_jobIn.load(); auto busy = [&] { return (int32_t)(g_jobOut.load() - to) < 0; }; if (!busy()) return; const uint64_t t = hostUs(); while (busy()) { g_gsWaiting = true; if (busy()) gsIdle().waitUs(2000); g_gsWaiting = false; } rt_gsWait += hostUs() - t; }
static uint64_t g_jobAt[256];
// The PS2 has always finished drawing by the time the game waits for the next picture, and the game relies on it when it reuses memory.
static void gsCatchUp() { while (g_jobIn.load() != g_jobOut.load() && hostUs() - g_jobAt[g_jobOut.load() & 255] > 12000) { const uint64_t t = hostUs(); g_gsWaiting = true; if (g_jobIn.load() != g_jobOut.load()) gsIdle().waitUs(1000); g_gsWaiting = false; rt_gsWait += hostUs() - t; } }
static void gsPush(const GsJob &j) { while (g_jobIn.load() - g_jobOut.load() >= 255) gsIdle().waitUs(200); g_jobs[g_jobIn.load() & 255] = j; g_jobAt[g_jobIn.load() & 255] = hostUs(); ++g_jobIn; gsGo().post(); }
// Colour tables (1 KB and less) are copied the moment a list is sent. The game rewrites some of them in place for every picture (the swirls are nothing but
// a changing table), and the drawing, which runs at the same time on another core, would otherwise read the next picture's table or a half-written one.
// In front of each copy stands where it came from, so that the picture store still recognises it.
static const uint64_t ORIG = 0x57505221434F5059ull; static const size_t SMBUF = 384 << 10; struct Small { struct E { uint32_t src, n; const uint8_t *p; }; std::vector<E> e; uint32_t job; }; static Small g_small[4]; static uint32_t g_smallAt; alignas(64) static uint8_t g_smallBuf[4][SMBUF]; std::atomic<uint64_t> rt_smUs{0}; std::atomic<unsigned> rt_smN{0};
extern std::atomic<unsigned> vid_reused;
#ifndef __vita__
std::atomic<unsigned> vid_reused{0};
#endif
// Movies arrive as thousands of 16x16 tiles whose picture is in video memory already: those are not copied. `one` is a single tile whose neighbour is not known yet.
template <class C> struct Tiles { C copy; uint32_t src = 0, n = 0; size_t at = 0; bool one = false, run = false;
    bool tile(uint32_t s, uint32_t k, const uint8_t *d, size_t where) { if (k != 64 || !vid_frame.load() || !vidIn(d)) { end(); return false; } if (run) return true; if (one) { one = false; run = true; } else { one = true; src = s; n = k; at = where; } return true; }
    void end() { if (one) { one = false; ++vid_reused; copy(src, n, at); } run = false; } };
template <class C> Tiles(C) -> Tiles<C>;
static uint8_t *putCopy(uint8_t *o, const uint8_t *d, uint32_t n) { memcpy(o, &ORIG, 8); const uint64_t a = (uintptr_t)d; memcpy(o + 8, &a, 8); memcpy(o + 16, d, n * 16); return o + 16; }
const uint8_t *gsOrigin(const uint8_t *d);
template <class F> static void chain(uint32_t chcr, uint32_t qwc, uint32_t madr, uint32_t tadr, uint32_t a0, uint32_t a1, F add)
{
    if (qwc) add(madr, qwc); uint32_t asr[2] = {a0, a1}; int depth = chcr >> 4 & 3; if ((chcr >> 2 & 3) != 1) return;
    for (int guard = 0; guard < 100000; ++guard)
    {
        const uint32_t *t = (const uint32_t *)dmaPtr(tadr); const uint32_t n = t[0] & 0xffff, id = t[0] >> 28 & 7, addr = t[1]; bool end = false; uint32_t src;
        switch (id)
        {
        case 0: src = addr; end = true; break; case 1: src = tadr + 16; tadr = src + n * 16; break; case 2: src = tadr + 16; tadr = addr; break; case 3: case 4: src = addr; tadr += 16; break;
        case 5: src = tadr + 16; if (depth < 2) asr[depth++] = src + n * 16; tadr = addr; break; case 6: src = tadr + 16; if (depth) tadr = asr[--depth]; else end = true; break; default: src = tadr + 16; end = true; break;
        }
        if (n) add(src, n); if (end || ((chcr & 0x80) && (t[0] >> 31))) break;
    }
}
static void gsPushList(GsJob j)
{
    const uint64_t t0 = hostUs(); const uint32_t i = g_smallAt++ & 3; Small &s = g_small[i]; while (!s.e.empty() && (int32_t)(g_jobOut.load() - s.job) <= 0) hostSleepUs(50); s.e.clear(); uint8_t *o = g_smallBuf[i], *end = o + SMBUF; uint32_t img = 0;
    Tiles t{[&](uint32_t src, uint32_t n, size_t) { if (o + n * 16 + 16 <= end) { const uint8_t *c = putCopy(o, dmaPtr(src), n); s.e.push_back({src, n, c}); o += n * 16 + 16; } }};
    chain(j.a, j.qwc, j.madr, j.tadr, j.asr[0], j.asr[1], [&](uint32_t src, uint32_t n)
    {
        const uint8_t *d = dmaPtr(src); if (n == img) { img = 0; if (!t.tile(src, n, d, 0) && n <= 64) t.copy(src, n, 0); return; }
        const uint64_t w = *(const uint64_t *)(d + n * 16 - 16); img = (w >> 58 & 3) == 2 ? (uint32_t)(w & 0x7fff) : 0; if (!img) img = ~0u;
    });
    t.end();
    rt_smUs += hostUs() - t0; ++rt_smN; s.job = g_jobIn.load(); j.sm = i + 1; gsPush(j);
}
static void dmaGif(uint32_t chcr, const GsJob &j)
{
    const bool mid = gsMid(); if (mid) gsReset(); // what an earlier, cut-off list left over must not be joined to this one
    uint32_t qwc = j.qwc, madr = j.madr, tadr = j.tadr, asr[2] = {j.asr[0], j.asr[1]}; int depth = (chcr >> 4) & 3;
    const Small *sm = j.sm ? &g_small[j.sm - 1] : nullptr; size_t sk = 0;
    if (qwc) { gsPacket(dmaPtr(madr), qwc); madr += qwc * 16; }
    if (((chcr >> 2) & 3) == 1) for (int guard = 0; guard < 200000; ++guard)
    {
        const uint32_t *t = (const uint32_t *)dmaPtr(tadr); const uint32_t n = t[0] & 0xffff, id = (t[0] >> 28) & 7, addr = t[1]; bool end = false; uint32_t src;
        switch (id)
        {
        case 0: src = addr; end = true; break; case 1: src = tadr + 16; tadr = src + n * 16; break; case 2: src = tadr + 16; tadr = addr; break; case 3: case 4: src = addr; tadr += 16; break;
        case 5: src = tadr + 16; if (depth < 2) asr[depth++] = src + n * 16; tadr = addr; break; case 6: src = tadr + 16; if (depth) tadr = asr[--depth]; else end = true; break; default: src = tadr + 16; end = true; break;
        }
#ifndef __vita__
        static const unsigned c0 = getenv("CHAIN") ? atoi(getenv("CHAIN")) : 0; if (c0 && g_vsyncs >= c0) { const uint32_t *w = (const uint32_t *)dmaPtr(src); fprintf(stderr, "%s%u %x: id %u n %u src %x next %x%s | %08x %08x %08x %08x\n", guard ? "  " : "LIST ", g_vsyncs.load(), (unsigned)((const uint8_t *)t - g_ram), id, n, src, tadr, gsMid() ? " MID" : "", n ? w[0] : 0, n ? w[1] : 0, n ? w[2] : 0, n ? w[3] : 0); }
#endif
        if (n) { if (sm && sk < sm->e.size() && sm->e[sk].src == src && sm->e[sk].n == n) gsPacket(sm->e[sk++].p, n); else gsPacket(dmaPtr(src), n); }
        if (gs_bad) { static int c; if (c++ < 20) hostLog("drawing list damaged: list %x, tag %d at %x (id %u, %u x 16 bytes from %x), half a packet left over before: %d, newer lists waiting: %u, vsync %u; %u ms after it was sent; last big write %x+%x from %x (no. %u), last disc read %x+%x", j.tadr, guard, tadr, id, n, src, (int)mid, g_jobIn.load() - g_jobOut.load() - 1, g_vsyncs.load(), (unsigned)((hostUs() - g_jobAt[g_jobOut.load() & 255]) / 1000), g_bigTo, g_bigN, g_bigRa, g_bigC, g_rdTo, g_rdN); gsReset(); break; }
        if (end || ((chcr & 0x80) && (t[0] >> 31))) break;
    }
    gsPacket(nullptr, 0); // end of this chain
    if (gsMid()) { static int c; if (c++ < 20) hostLog("drawing list %x ended in the middle of a packet: %u ms after it was sent, mode %u for %u pictures, vsync %u, last disc read %x+%x, last big write %x+%x", j.tadr, (unsigned)((hostUs() - g_jobAt[g_jobOut.load() & 255]) / 1000), g_mode, g_modeFor, g_vsyncs.load(), g_rdTo, g_rdN, g_bigTo, g_bigN); }
}
static void gsWorker()
{
    for (;;) { gsGo().wait(); if (g_jobIn.load() == g_jobOut.load()) continue; const uint64_t t = hostUs(); extern uint32_t gx_list; ++gx_list; const GsJob &j = g_jobs[g_jobOut.load() & 255]; if (j.kind == 0) dmaGif(j.a, j); else if (j.kind == 3) snapDraw(j.a); else if (j.kind == 2) { if (gsMid()) hostLog("drawing stream reset with half a packet left"); gsReset(); } else gsPriv(j.a, j.v); rt_gsBusy += hostUs() - t; ++g_jobOut; if (g_gsWaiting) gsIdle().post(); }
}
static void dmaSpr(bool to) { const uint32_t b = (to ? 0xD400 : 0xD000) >> 2, q = g_hw[b + 8] & 0xffff, sadr = g_hw[b + 32] & 0x3ff0, madr = g_hw[b + 4]; if (to) memcpy(g_spad + sadr, g_ram + (madr & 0x1fffff0), std::min(q * 16, 0x4000 - sadr)); else memcpy(g_ram + (madr & 0x1fffff0), g_spad + sadr, std::min(q * 16, 0x4000 - sadr)); g_hw[b] &= ~0x100u; g_hw[b + 8] = 0; }
// Letter sheets (up to 8 KB) that the drawing takes straight from the game's memory: for every 4 KB the last four of them and the list they were last drawn in. The game writes the next
// word into a sheet letter by letter (17e7d0, through the C library's memcpy) while the picture before may still be drawing the old word: a white box for one picture. So a write
// into such a sheet waits for the drawing. In matches the lists overlap with the game on the PS2 as well, and nothing is checked.
struct Sheet { uint32_t lo, hi, list; }; static Sheet g_sheet[8192][4]; unsigned rt_waited; extern unsigned gx_flips; // counted in pictures: the list counter also moves with every small command sent to the drawing
void rtSheet(uint32_t a, uint32_t n) { for (uint32_t p = a >> 12, e = (a + n - 1) >> 12; p <= e && p < 8192; ++p) { Sheet *s = g_sheet[p]; int k = 0; for (int i = 0; i < 4; ++i) { if (s[i].lo == a) { k = i; break; } if (s[i].list < s[k].list) k = i; } s[k] = {a, a + n, gx_flips + 1}; } }
void rtWrite(uint32_t to, uint32_t n, uint32_t ra)
{
    if (n >= 16384) { rtBigWrite(to, n, ra); return; } if (g_mode || !n || g_jobIn.load() == g_jobOut.load()) return; const uint32_t a = to & 0x1ffffff, z = a + n, now = gx_flips + 1;
    for (uint32_t p = a >> 12, e = (z - 1) >> 12; p <= e && p < 8192; ++p) for (const Sheet &s : g_sheet[p]) if (s.hi > a && s.lo < z && now - s.list <= 1) { ++rt_waited; gsSync(); return; }
}
void rtBigWrite(uint32_t to, uint32_t n, uint32_t ra) { g_bigTo = to & 0x1ffffff; g_bigN = n; g_bigRa = ra; ++g_bigC; gsSync(); }
static uint32_t csr() { return 0x551B4008u | ((g_vsyncs.load() & 1) << 13); }
static int g_curId();
// The game draws in turns (mode 0: it waits for each list) or overlapping (mode 1, matches). While a match is being set up it still moves memory around,
// and the first pictures are slow here because everything is new: for the first second of mode 1 it waits as well.
// In menus (mode 0) the game waits for the drawing and reuses its list at once, so game and drawing took turns and heavy menus fell to 30 pictures a second.
// On a settled menu the commands (about 0.2 MB) are copied when the list is sent; picture data stays where it is. The drawing then reads the copy and the game can go on.
unsigned rt_mode() { return g_mode; }
static bool settled() { return g_mode == 0 && g_modeFor >= 60; }
struct Seg { const uint8_t *p; uint32_t n; }; struct Snap { std::vector<Seg> seg; std::vector<uint8_t> buf; size_t used; uint32_t job; }; static Snap g_snap[4]; static uint32_t g_snapAt;
const uint8_t *gsOrigin(const uint8_t *d)
{
    bool own = d >= g_smallBuf[0] + 16 && d < g_smallBuf[0] + sizeof g_smallBuf; for (int k = 0; k < 4 && !own; ++k) { const auto &b = g_snap[k].buf; own = !b.empty() && d >= b.data() + 16 && d < b.data() + b.size(); }
    if (!own) return d; uint64_t m, a; memcpy(&m, d - 16, 8); memcpy(&a, d - 8, 8); return m == ORIG ? (const uint8_t *)(uintptr_t)a : d;
}
// (Copying every changed picture here before letting the game go on was tried: in none of the cases had the game overwritten one, and heavy menus fell to 36 pictures a second.)
static void snapDraw(uint32_t i) { Snap &s = g_snap[i]; for (const Seg &g : s.seg) { gsPacket(g.p ? g.p : s.buf.data(), g.n); if (gs_bad) { gsReset(); break; } } gsPacket(nullptr, 0); if (gsMid()) gsReset(); }
unsigned rt_noRoom, rt_snapN; uint64_t rt_snapUs;
static void snapSend(uint32_t chcr, uint32_t qwc, uint32_t madr, uint32_t tadr, uint32_t a0, uint32_t a1)
{
    const uint32_t i = g_snapAt++ & 3; Snap &s = g_snap[i]; while (s.seg.size() && (int32_t)(g_jobOut.load() - s.job) <= 0) hostSleepUs(50); const uint64_t t0 = hostUs(); if (s.buf.empty()) s.buf.resize(3 << 19); s.seg.clear(); s.used = 0; uint32_t img = 0; // size of the picture data that must come next
    // Colour tables (up to 1 KB) are copied too, each one once however often the list sends it. (Copying the 8 KB letter sheets as well cost 2.6 ms per picture; a write into one of
    // them waits for the drawing instead, see rtWrite.)
    struct Seen { uint32_t src, n, list; const uint8_t *p; }; static Seen seen[512]; static uint32_t list; ++list;
    Tiles t{[&](uint32_t src, uint32_t n, size_t at)
    {
        uint32_t h = (src >> 4) * 2654435761u >> 23; int k = 0; while (k < 8 && seen[(h + k) & 511].list == list && !(seen[(h + k) & 511].src == src && seen[(h + k) & 511].n == n)) ++k;
        Seen &e = seen[(h + k) & 511]; if (k < 8 && e.list == list) { s.seg[at].p = e.p; return; }
        if (s.used + n * 16 + 16 > s.buf.size()) { ++rt_noRoom; return; } s.seg[at].p = putCopy(s.buf.data() + s.used, dmaPtr(src), n); s.used += n * 16 + 16; if (k < 8) e = {src, n, list, s.seg[at].p};
    }};
    auto add = [&](uint32_t src, uint32_t n)
    {
        const uint8_t *d = dmaPtr(src); if (n && n == img) { const size_t at = s.seg.size(); const bool movie = t.tile(src, n, d, at); s.seg.push_back({d, n}); if (!movie && n <= 64) t.copy(src, n, at); img = 0; return; }
        if (s.used + n * 16 > s.buf.size()) { s.seg.push_back({d, n}); img = 0; return; }
        uint8_t *o = s.buf.data() + s.used; memcpy(o, d, n * 16); const uint64_t *w = (const uint64_t *)(o + n * 16 - 16); img = (w[0] >> 58 & 3) == 2 ? (uint32_t)(w[0] & 0x7fff) : 0; s.used += n * 16;
        if (!s.seg.empty() && s.seg.back().p + s.seg.back().n * 16 == o) s.seg.back().n += n; else s.seg.push_back({o, n});
    };
    if (qwc) add(madr, qwc); uint32_t asr[2] = {a0, a1}; int depth = chcr >> 4 & 3;
    if ((chcr >> 2 & 3) == 1) for (int guard = 0; guard < 100000; ++guard)
    {
        const uint32_t *t = (const uint32_t *)dmaPtr(tadr); const uint32_t n = t[0] & 0xffff, id = t[0] >> 28 & 7, addr = t[1]; bool end = false; uint32_t src;
        switch (id)
        {
        case 0: src = addr; end = true; break; case 1: src = tadr + 16; tadr = src + n * 16; break; case 2: src = tadr + 16; tadr = addr; break; case 3: case 4: src = addr; tadr += 16; break;
        case 5: src = tadr + 16; if (depth < 2) asr[depth++] = src + n * 16; tadr = addr; break; case 6: src = tadr + 16; if (depth) tadr = asr[--depth]; else end = true; break; default: src = tadr + 16; end = true; break;
        }
        if (n) add(src, n); if (end || ((chcr & 0x80) && (t[0] >> 31))) break;
    }
    t.end();
    rt_snapUs += hostUs() - t0; ++rt_snapN;
    s.job = g_jobIn.load(); gsPush({3, i, 0});
}
static void kicked() { const uint32_t o = G32(0x362B60) & 0x1ffffff, m = o ? G32(o + 0x18) : 0; if (m != g_mode) { g_mode = m; g_modeFor = 0; } if (++g_modeFor < 60) gsSync(); }
uint64_t leanSlowR(LeanCtx *c0, uint32_t a, int n)
{
    KGuard kg(c0); uint64_t v = 0; if (a >> 28 == 7) { memcpy(&v, g_spad + (a & 0x3fff), n); return v; }
    const uint32_t p = phys(a); if (p < 0x2000000) { memcpy(&v, g_ram + p, n); return v; }
    if (p >= 0x10000000 && p < 0x10010000)
    {
        if (p < 0x10002000 && !(p & 0x7ff)) return (uint32_t)((hostUs() - g_t0Base) / 64) & 0xffff; // line counter
        if (p == 0x1000F520) return 0; if (p == 0x10003020) { gsSync(); return 0; }
        if (((p & 0xff00) == 0xA000 || (p & 0xfff0) == 0xE010) && !settled()) gsSync();
        return g_hw[(p & 0xffff) >> 2];
    }
    if (p == 0x12001000) return csr();
    static unsigned c; if (c++ < 20) hostLog("read of %x (thread %d ra %x sp %x)", a, g_curId(), (uint32_t)c0->lo[31], (uint32_t)c0->lo[29]); return 0;
}
void leanSlowW(LeanCtx *c0, uint32_t a, uint64_t v, int n)
{
    KGuard kg(c0);
    if (a >> 28 == 7) { memcpy(g_spad + (a & 0x3fff), &v, n); return; }
    const uint32_t p = phys(a); if (p < 0x2000000) { memcpy(g_ram + p, &v, n); return; }
    if (p >= 0x10000000 && p < 0x10010000)
    {
        const uint32_t r = p & 0xffff; if (r < 0x2000 && !(r & 0x7ff)) { g_t0Base = hostUs(); return; }
        if (r == 0x3000 && (v & 1)) { gsPush({2, 0, 0}); return; }
        if ((r & 0xff00) == 0xA000 && (!settled() || (r == 0xA000 && (v & 0x10C) == 0x104))) gsSync(); g_hw[r >> 2] = (uint32_t)v; if (v & 0x100) { if (r == 0xA000 && settled()) { snapSend((uint32_t)v, g_hw[0xA020 >> 2] & 0xffff, g_hw[0xA010 >> 2], g_hw[0xA030 >> 2], g_hw[0xA040 >> 2], g_hw[0xA050 >> 2]); g_hw[0xA020 >> 2] = 0; g_hw[0xA000 >> 2] = (uint32_t)v & ~0x100u; kicked(); } else if (r == 0xA000) gsPushList({0, (uint32_t)v, 0, g_hw[0xA020 >> 2] & 0xffff, g_hw[0xA010 >> 2], g_hw[0xA030 >> 2], {g_hw[0xA040 >> 2], g_hw[0xA050 >> 2]}}), g_hw[0xA020 >> 2] = 0, g_hw[0xA000 >> 2] = (uint32_t)v & ~0x100u, kicked(); /* for the game the transfer is over at once */ else if (r == 0xD400) dmaSpr(true); else if (r == 0xD000) dmaSpr(false); else if (static int once = 0; r == 0x9000 && once++ < 5 ? (hostLog("VIF1 dma chcr %x madr %x qwc %x tadr %x", (uint32_t)v, g_hw[0x9010 >> 2], g_hw[0x9020 >> 2], g_hw[0x9030 >> 2]), false) : false) {} else if (r == 0x9000 || r == 0x8000 || r == 0xB000 || r == 0xB400) g_hw[r >> 2] &= ~0x100u; }
        return;
    }
    if (p >= 0x12000000 && p < 0x12002000) { gsPush({1, p, v}); return; }
    static unsigned c; if (c++ < 20) hostLog("write of %x", a);
}

// ---- threads ----
enum { RUN = 1, READY = 2, WAIT = 4, DORMANT = 0x10 };
struct Thread { int id, prio, prio0, state = DORMANT, wakeups = 0, waitSema = -1; bool sleeping = false, started = false, kill = false; volatile bool pre = false, parked = false, gone = false; volatile int kd = 1; uint64_t until = 0; uint32_t entry = 0, stack = 0, stackSize = 0, gp = 0, arg = 0; int result = 0; uint64_t host = 0; HostSem go; jmp_buf out; LeanCtx ctx; };
struct Sema { int count, max; };
static std::map<int, Thread *> g_thr; static std::map<int, Sema> g_sem; static int g_nextThr = 1, g_nextSem = 1; static Thread *volatile g_cur; static std::deque<Thread *> g_ready; static HostSem g_event; static bool g_inInt = false; static uint32_t g_vsDone = 0, g_vsCb = 0; static LeanCtx g_ictx; static std::atomic<int> g_ioDone{0};
static uint32_t g_lastRa() { return g_cur ? (uint32_t)g_cur->ctx.lo[31] : 0; }
static int g_curId() { return g_cur ? g_cur->id : 0; }
static void makeReady(Thread *t) { t->state = READY; t->sleeping = false; t->waitSema = -1; t->until = 0; g_ready.push_back(t); }
static Thread *best() { Thread *b = nullptr; for (Thread *t : g_ready) if (!b || t->prio < b->prio) b = t; return b; }
static void callInt(uint32_t fn, uint32_t a0, uint32_t a1 = 0) { memset(&g_ictx, 0, sizeof g_ictx); g_ictx.lo[29] = 0xEFF00; g_ictx.lo[28] = GP; g_ictx.lo[4] = a0; g_ictx.lo[5] = a1; const bool o = g_inInt; g_inInt = true; leanLookup(fn)(g_ram, &g_ictx); g_inInt = o; }
static Thread *g_poked; static volatile bool g_poke; unsigned rt_pokes; // stress test: a most important thread that does nothing but cut in
struct IoWait { Thread *t; std::atomic<bool> done{false}; }; static std::vector<IoWait *> g_io;
static void events()
{
    if (g_inInt) return;
    while (g_vsDone != g_vsyncs.load()) { ++g_vsDone; if (g_vsyncs.load() - g_vsDone > 4) g_vsDone = g_vsyncs.load(); if (g_vsCb) callInt(g_vsCb, 2); for (auto &x : g_thr) if (x.second->waitSema == -2) { makeReady(x.second); } }
    if (g_poke) { g_poke = false; if (g_poked && g_poked->waitSema == -9) makeReady(g_poked); }
    const uint64_t now = hostUs(); for (auto &x : g_thr) { Thread *t = x.second; if (t->until && now >= t->until) makeReady(t); }
    for (size_t i = 0; i < g_io.size();) if (g_io[i]->done.load()) { makeReady(g_io[i]->t); g_io[i] = g_io.back(); g_io.pop_back(); } else ++i;
}
// ---- changing places in the middle of a computation, as the PS2 does ----
// Without this a thread that unpacks data kept the processor until it waited for something by itself, and the screen effects stood still meanwhile.
// On the Vita every thread of the game is a real one on core 0, with priorities like the game's. wpr_irq (highest, same core) runs at every screen refresh: if a more
// important thread is ready it becomes the current one, and the interrupted one simply is not scheduled until the others wait. It is never interrupted inside a system call (kd > 0).
static volatile bool g_need = false; static HostSem &irq() { static HostSem s; return s; } unsigned rt_preempts;
// A post of `go` is only a hint to look again: whoever waits goes on only when g_cur really is that thread. (Without the check a signal left over from a close race let
// a thread run out of turn; the game froze after half an hour.) wpr_irq can come in anywhere here, so `pre` is cleared before the thread becomes the current one.
static void handTo(Thread *n) { const bool aside = n->pre; n->pre = false; g_cur = n; if (!aside || n->parked) n->go.post(); }
static void waitTurn(Thread *t) { while (g_cur != t && !t->kill) t->go.wait(); }
static Thread *ofCtx(LeanCtx *c) { return (Thread *)((char *)c - offsetof(Thread, ctx)); }
static void preempt();
#ifdef __vita__
void kEnter(LeanCtx *c)
{
    if (c == &g_ictx) return; Thread *t = ofCtx(c); ++t->kd; if (t->kd != 1 || g_cur == t) return;
    t->parked = true; while (g_cur != t) { if (t->kill) longjmp(t->out, 1); t->go.wait(); } t->parked = false; if (t->kill) longjmp(t->out, 1); // set aside earlier: wait for the turn
}
void kLeave(LeanCtx *c) { if (c == &g_ictx) return; Thread *t = ofCtx(c); if (t->kd == 1 && g_need && g_cur == t && !g_inInt) { g_need = false; preempt(); } --t->kd; }
static void irqLoop()
{
    hostFp(); for (;;)
    {
        irq().wait(); Thread *t = g_cur; if (!t || t->state != RUN) continue; if (t->kd || g_inInt) { g_need = true; continue; }
        events(); Thread *b = best(); if (!b || b->prio >= t->prio) continue;
        t->state = READY; t->pre = true; g_ready.push_front(t); g_ready.erase(std::find(g_ready.begin(), g_ready.end(), b)); b->state = RUN; ++rt_preempts; handTo(b);
    }
}
#else
void kEnter(LeanCtx *) {} void kLeave(LeanCtx *) {}
#endif
static int hostPrioOf(int p) { return p <= 1 ? 0 : p < 60 ? -1 : p < 90 ? -2 : p < 110 ? -3 : -4; }
// Give the CPU to the best ready thread. The caller has already set its own state.
static bool dispatch() // true if the caller is running again
{
    Thread *me = g_cur, *n; const bool leaving = me->state == DORMANT;
    for (;;)
    {
        events(); n = best(); if (n) break;
        uint64_t w = 20000; const uint64_t now = hostUs(); for (auto &x : g_thr) if (x.second->until) w = std::min<uint64_t>(w, x.second->until > now ? x.second->until - now : 0); { const uint64_t a = hostUs(); g_event.waitUs(std::max<uint64_t>(w, 50)); rt_idleUs += hostUs() - a; }
    }
    g_ready.erase(std::find(g_ready.begin(), g_ready.end(), n)); n->state = RUN; if (n == me) return true; handTo(n); if (leaving) return false;
    waitTurn(me); if (me->kill) longjmp(me->out, 1); return true;
}
static void preempt() { if (g_inInt) return; events(); Thread *b = best(); if (b && b->prio < g_cur->prio) { g_cur->state = READY; g_ready.push_front((Thread *)g_cur); dispatch(); } }
static void block() { g_cur->state = WAIT; dispatch(); }
static void threadMain(Thread *t)
{
    hostFp(); t->host = hostSelf(); if (t == g_poked) { waitTurn(t); for (;;) { ++rt_pokes; t->waitSema = -9; block(); } } waitTurn(t);
    for (;;)
    {
        if (!t->kill && !setjmp(t->out)) { memset(&t->ctx, 0, sizeof t->ctx); t->ctx.lo[29] = t->stack + t->stackSize - 0x2A0; t->ctx.lo[28] = t->gp; t->ctx.lo[4] = t->arg; t->kd = 0; leanLookup(t->entry)(g_ram, &t->ctx); }
        t->kd = 1; t->pre = t->parked = false; if (t->kill) { t->gone = true; return; } // terminated from outside: the CPU was already handed on
        t->state = DORMANT; t->started = false; if (!dispatch()) waitTurn(t);
    }
}
unsigned mv_get, mv_end, mv_feed, mv_reset, mv_data;
// Who has used the game's core since the last call? (only looked at when the core never rests)
void rtWho() { static std::map<uint64_t, uint64_t> was; char b[900]; int l = 0; for (auto &x : g_thr) { Thread *t = x.second; if (!t->host) continue; const uint64_t c = hostCpu(t->host), d = c - was[t->host]; was[t->host] = c; if (l < 800) l += snprintf(b + l, sizeof b - l, " %d(prio %d): %u ms state %d sema %d ra %x%s;", t->id, t->prio, (unsigned)(d / 1000), t->state, t->waitSema, (unsigned)t->ctx.lo[31], t->pre ? " aside" : ""); } hostLog("core time by thread:%s movie calls: picture %u end? %u feed %u reset %u data %u", b, mv_get, mv_end, mv_feed, mv_reset, mv_data); mv_get = mv_end = mv_feed = mv_reset = mv_data = 0; }
unsigned rtMode() { return g_mode; }
void rtStall(unsigned n) { Thread *c = g_cur; if (!c) return; char b[400]; int l = 0; b[0] = 0; for (Thread *t : {c, g_thr.count(1) ? g_thr[1] : c}) l += snprintf(b + l, sizeof b - l, " thread %d state %d sema %d ra %x;", t->id, t->state, t->waitSema, (unsigned)t->ctx.lo[31]); hostLog("no new picture for %u refreshes:%s mode %u, disc waits %u, drawing jobs %u, last disc read %x+%x", n, b, g_mode, (unsigned)g_io.size(), g_jobIn.load() - g_jobOut.load(), g_rdTo, g_rdN); }
void rtDump() { Thread *c = g_cur; hostLog("the game stands still: current thread %d, in interrupt %d, vsync %u seen %u, disc waits %u, ready %u, drawing jobs left %u", c ? c->id : 0, (int)g_inInt, g_vsyncs.load(), g_vsDone, (unsigned)g_io.size(), (unsigned)g_ready.size(), g_jobIn.load() - g_jobOut.load()); for (auto &x : g_thr) { Thread *t = x.second; hostLog("  thread %d (%x) prio %d state %d sema %d kd %d aside %d parked %d ra %x sp %x", t->id, t->entry, t->prio, t->state, t->waitSema, (int)t->kd, (int)t->pre, (int)t->parked, (unsigned)t->ctx.lo[31], (unsigned)t->ctx.lo[29]); } }
static int createThread(uint32_t entry, uint32_t stack, uint32_t size, uint32_t gp, int prio) { Thread *t = new Thread; t->id = g_nextThr++; t->entry = entry; t->stack = stack; t->stackSize = size; t->gp = gp; t->prio = t->prio0 = prio; g_thr[t->id] = t; char n[32]; snprintf(n, sizeof n, "guest%d_%x", t->id, entry); hostThread(n, hostPrioOf(prio), 0, 512 * 1024, [t] { threadMain(t); }); return t->id; }
static void letGo(Thread *t) { t->kill = true; t->go.post(); for (int i = 0; t->pre && !t->gone && i < 100; ++i) hostSleepUs(200); } // an interrupted thread ends at its next system call; give it the time
static Thread *thr(uint32_t id) { if (!id) return g_cur; auto i = g_thr.find((int)id); return i == g_thr.end() ? nullptr : i->second; }
LEAN(1105a0) { const uint32_t p = A(4); RETV(createThread(G32(p + 4), G32(p + 8), G32(p + 12), G32(p + 16), G32(p + 20))); }
LEAN(1105b0) { Thread *t = thr(A(4)); if (!t || t == g_cur) RETV(-1); const int id = t->id; t->kill = true; g_ready.erase(std::remove(g_ready.begin(), g_ready.end(), t), g_ready.end()); g_thr.erase(id); letGo(t); RETV(id); } // host side is left to unwind
static void startThread(LeanCtx *ctx, uint32_t id, uint32_t arg) { Thread *t = thr(id); if (!t || t->state != DORMANT) { ctx->lo[2] = (uint64_t)-1; return; } t->arg = arg; t->prio = t->prio0; t->wakeups = 0; makeReady(t); ctx->lo[2] = id; preempt(); }
LEAN(1118e0) { startThread(ctx, A(4), A(5)); }
LEAN(1105c0) { startThread(ctx, A(4), A(5)); }
LEAN(1105d0) { longjmp(g_cur->out, 1); }
LEAN(1105f0) { Thread *t = thr(A(4)); if (!t) RETV(-1); LO(2) = t->id; if (t == g_cur) longjmp(g_cur->out, 1); g_ready.erase(std::remove(g_ready.begin(), g_ready.end(), t), g_ready.end()); // terminate: replace the host thread with a fresh dormant one
    Thread *n = new Thread; n->id = t->id; n->entry = t->entry; n->stack = t->stack; n->stackSize = t->stackSize; n->gp = t->gp; n->prio = n->prio0 = t->prio0; g_thr[t->id] = n; letGo(t); hostThread("guest", hostPrioOf(n->prio), 0, 512 * 1024, [n] { threadMain(n); }); }
LEAN(110630) { Thread *t = thr(A(4)); if (!t) RETV(-1); const int o = t->prio; t->prio = (int)A(5); if (t->host) hostPrio(t->host, hostPrioOf(t->prio)); LO(2) = o; preempt(); }
LEAN(110690) { RETV(g_cur->id); }
LEAN(110670) { Thread *t = thr(A(4)); if (!t || t->state != WAIT) RETV(-1); makeReady(t); LO(2) = A(4); preempt(); }
LEAN(110650) { g_cur->state = READY; g_ready.push_back((Thread *)g_cur); LO(2) = A(4); dispatch(); }
static int refer(uint32_t id, uint32_t p) { Thread *t = thr(id); if (!t) return -1; const int st = t->state; if (p) { const uint32_t v[12] = {(uint32_t)st, t->entry, t->stack, t->stackSize, t->gp, (uint32_t)t->prio0, (uint32_t)t->prio, 0, 0, t->state == WAIT ? (t->waitSema > 0 ? 2u : 1u) : 0u, (uint32_t)std::max(t->waitSema, 0), (uint32_t)t->wakeups}; memcpy(g_ram + (p & 0x1ffffff), v, 48); } return st; }
LEAN(1106a0) { if (!g_inInt) events(); RETV(refer(A(4), A(5))); }
LEAN(1106b0) { RETV(refer(A(4), A(5))); }
LEAN(1106c0) { events(); if (g_cur->wakeups) { --g_cur->wakeups; LO(2) = g_cur->id; preempt(); return; } g_cur->sleeping = true; LO(2) = g_cur->id; block(); }
static int wake(uint32_t id) { Thread *t = thr(id); if (!t) return -1; if (t->state == WAIT && t->sleeping) makeReady(t); else ++t->wakeups; return t->id; }
LEAN(1106d0) { LO(2) = (int64_t)wake(A(4)); preempt(); }
LEAN(1106e0) { LO(2) = (int64_t)wake(A(4)); }
LEAN(111668) { LO(2) = (int64_t)wake(A(4)); }
static int cancelWake(uint32_t id) { Thread *t = thr(id); if (!t) return -1; const int n = t->wakeups; t->wakeups = 0; return n; }
LEAN(1106f0) { RETV(cancelWake(A(4))); }
LEAN(110700) { RETV(cancelWake(A(4))); }
LEAN(1107a0) { const uint32_t p = A(4); const int id = g_nextSem++; g_sem[id] = {(int)G32(p + 8), (int)G32(p + 4)}; RETV(id); }
LEAN(1107b0) { const int id = (int)A(4); if (!g_sem.erase(id)) RETV(-1); for (auto &x : g_thr) if (x.second->waitSema == id) makeReady(x.second); LO(2) = id; preempt(); }
static int signal(int id) { auto i = g_sem.find(id); if (i == g_sem.end()) return -1; Thread *w = nullptr; for (auto &x : g_thr) if (x.second->state == WAIT && x.second->waitSema == id && (!w || x.second->prio < w->prio)) w = x.second; if (w) makeReady(w); else if (i->second.count < i->second.max) ++i->second.count; else return -1; return id; }
LEAN(1107c0) { LO(2) = (int64_t)signal((int)A(4)); preempt(); }
LEAN(1107d0) { LO(2) = (int64_t)signal((int)A(4)); }
LEAN(1107e0) { events(); auto i = g_sem.find((int)A(4)); if (i == g_sem.end()) RETV(-1); LO(2) = A(4); if (i->second.count > 0) { --i->second.count; preempt(); return; } g_cur->waitSema = (int)A(4); block(); }
LEAN(1107f0) { events(); auto i = g_sem.find((int)A(4)); if (i == g_sem.end() || i->second.count <= 0) { LO(2) = (uint64_t)-1; preempt(); return; } --i->second.count; RETV(A(4)); }
LEAN(111270) { RETV(g_inInt ? 1 : 0); }
static void sleepUs(uint64_t us) { g_cur->until = hostUs() + std::max<uint64_t>(us, 1); block(); }
LEAN(111818) { LO(2) = 0; sleepUs(A(4)); }
LEAN(111578) { LO(2) = 0; } // InitThread
LEAN(11aff8) { LO(2) = 0; }
LEAN(11b0d0) { LO(2) = 0; }
LEAN(11b9b8) { LO(2) = hostUs() * 147456ull / 1000; } LEAN(11ba08) { LO(2) = hostUs() * 147456ull / 1000; } // system time in bus clocks
LEAN(11a8b0) { LO(2) = 1; }
LEAN(110a20) {} LEAN(110ff0) {} LEAN(111098) {} LEAN(111130) {}
static uint32_t g_brk; LEAN(110ea0) { const uint32_t o = g_brk, n = o + A(4); if (n > HEAP_END) RETV(-1); g_brk = n; LO(2) = o; }
// ---- vertical blank ----
static void waitVsync() { g_cur->waitSema = -2; block(); gsCatchUp(); }
LEAN(103da8) { waitVsync(); RETV(g_vsyncs.load() & 1); }
LEAN(110c30) { waitVsync(); LO(2) = 0; }
LEAN(110cc0) { waitVsync(); LO(2) = 0; }
LEAN(104158) { const uint32_t o = g_vsCb; g_vsCb = A(4); LO(2) = o; }
uint64_t rtRunning() { return g_cur ? g_cur->host : 0; } int rtRunId() { return g_cur ? g_cur->id * 1000 + g_cur->prio : 0; }
void rtVsync() { ++g_vsyncs; g_event.post(); irq().post(); }
LEAN(1030c0) { LO(2) = 0; } LEAN(1103a0) { gsPriv(0x12000020, (A(4) & 1) | (A(6) & 1) << 1); }
LEAN(110ae0) {}
LEAN(103e40)
{ // "wait until drawing is finished". The end-of-picture routine (return address 136e84) alternates two lists even where game and drawing take turns (mode 0),
  // so on a settled screen the drawing may run on into the next picture; the next list waits for it anyway. Everywhere else the wait is real.
    if (!(A(31) == 0x136E84 && settled())) gsSync(); LO(2) = 0;
}
// ---- disc ----
struct DiscFile { const char *name; uint32_t lsn, size; FILE *f; }; static DiscFile g_files[] = {{"FPR.ROM", 0x1000, 806027264u, nullptr}, {"SLUS_217.02", 0x100, 2449840u, nullptr}, {"SYSTEM.CNF", 0x80, 57, nullptr}};
static HostSem g_ioGo; static std::mutex g_ioM; static std::deque<std::function<void()>> g_ioQ;
static void ioLoop() { for (;;) { g_ioGo.wait(); std::function<void()> f; { std::lock_guard<std::mutex> l(g_ioM); f = std::move(g_ioQ.front()); g_ioQ.pop_front(); } f(); g_event.post(); irq().post(); } }
static void onIo(std::function<void()> f) { IoWait w; w.t = g_cur; g_io.push_back(&w); { std::lock_guard<std::mutex> l(g_ioM); g_ioQ.push_back([&w, f] { f(); w.done = true; }); } g_ioGo.post(); g_cur->state = WAIT; g_cur->waitSema = -3; dispatch(); }
// The game was made around a disc drive: while it loads, the screen effects play on, and the memory they live in is filled only when the drive gets there.
// Data that arrives at once cuts them off. So a read takes about as long as it did on the PS2: a pause when the drive has to move, then 5 MB a second.
static uint32_t g_discAt; static int g_seekMs = 70, g_kbs = 5000;
static void discWait(uint32_t l, uint32_t n, uint64_t t0)
{
#ifndef __vita__
    static bool once; if (!once) { once = true; if (getenv("SEEK")) g_seekMs = atoi(getenv("SEEK")); if (getenv("KBS")) g_kbs = atoi(getenv("KBS")); }
#endif
    const uint32_t gap = l >= g_discAt ? l - g_discAt : g_discAt - l; g_discAt = l + n; if (g_mode != 1) return; /* only the match scenes have such effects; menus load as fast as they can */ const uint64_t seek = gap == 0 ? 0 : gap < 64 ? g_seekMs * 150ull : gap < 4096 ? g_seekMs * 500ull : g_seekMs * 1000ull, due = t0 + seek + n * 2000000ull / g_kbs;
    static unsigned cnt; static uint64_t tot; ++cnt; tot += due - t0; if (getenv("DISCLOG")) fprintf(stderr, "DISC %u %x+%x %u ms, %u reads %u ms in all\n", g_vsyncs.load(), l, n, (unsigned)((due - t0) / 1000), cnt, (unsigned)(tot / 1000));
    while (hostUs() < due) hostSleepUs(std::min<uint64_t>(due - hostUs(), 4000));
}
std::atomic<unsigned> rt_cardUs{0}, rt_cardKB{0};
static bool discRead(uint32_t lsn, uint32_t n, uint8_t *dst)
{
    for (auto &d : g_files) if (lsn >= d.lsn && lsn < d.lsn + (d.size + 2047) / 2048)
    {
        if (!d.f) { char p[256]; snprintf(p, sizeof p, "%s%s", hostDir(), d.name); d.f = fopen(p, "rb"); if (!d.f) { hostLog("cannot open %s", p); return false; } setvbuf(d.f, nullptr, _IONBF, 0); /* straight into the game's memory: with its usual small buffer fread went to the card once for every KB (3.4 MB/s) */ }
        fseek(d.f, (long)(lsn - d.lsn) * 2048, SEEK_SET); const size_t got = fread(dst, 1, (size_t)n * 2048, d.f); if (got < (size_t)n * 2048) memset(dst + got, 0, (size_t)n * 2048 - got); return true;
    }
    hostLog("disc read outside known files: sector %x", lsn); return false;
}
LEAN(11f5d0) { LO(2) = 1; }
LEAN(11eda8) { const char *n = (const char *)P(5); hostLog("search file %s (%x %x ra %x)", n, A(4), A(5), A(31)); for (auto &d : g_files) if (strstr(n, d.name)) { uint32_t *o = (uint32_t *)P(4); o[0] = d.lsn; o[1] = d.size; memset(o + 2, 0, 24); strncpy((char *)(o + 2), d.name, 15); RETV(1); } RETV(0); }
static uint32_t g_mvSector, g_mvLast; // which movie the game is about to play
LEAN(11fcf0) { const uint32_t l = A(4), n = A(5); for (uint32_t m : {0x314bcu, 0x33445u, 0x35156u, 0x36fb7u, 0x38b3cu, 0x3aabdu, 0x3c7eeu, 0x3e64fu, 0x438deu, 0x502efu}) if (l == m) g_mvSector = m; static int c; if (c++ < 60 || l == g_mvSector) hostLog("read sector %x+%x to %x (vsync %u)", l, n, A(6), g_vsyncs.load()); uint8_t *d = P(6); g_rdTo = A(6) & 0x1ffffff; g_rdN = n * 2048; LO(2) = 1; const uint32_t upTo = g_jobIn.load(); onIo([=] { const uint64_t t0 = hostUs(); while ((int32_t)(g_jobOut.load() - upTo) < 0) hostSleepUs(200); discWait(l, n, t0); const uint64_t t1 = hostUs(); discRead(l, n, d); const uint64_t u = hostUs() - t1; rt_cardUs += u; rt_cardKB += n * 2; if (u > 150000) hostLog("the card was slow: %u ms for %u KB", (unsigned)(u / 1000), n * 2); }); }
LEAN(11f2b8) { LO(2) = 0; } LEAN(11f358) { LO(2) = 0; } LEAN(11ff90) { LO(2) = 0; } LEAN(11fed0) { LO(2) = 0x14; } LEAN(1200e0) { LO(2) = 1; } LEAN(120028) { LO(2) = 1; }
static uint8_t bcd(int v) { return (uint8_t)((v / 10) << 4 | v % 10); }
LEAN(1201d8) { time_t n = time(nullptr); tm *l = localtime(&n); uint8_t *c = P(4); c[0] = 0; c[1] = bcd(l->tm_sec); c[2] = bcd(l->tm_min); c[3] = bcd(l->tm_hour); c[4] = 0; c[5] = bcd(l->tm_mday); c[6] = bcd(l->tm_mon + 1); c[7] = bcd(l->tm_year % 100); LO(2) = 1; }
// ---- I/O processor: no real one; modules "load", calls succeed ----
LEAN(113d60) { LO(2) = 0; } LEAN(1158c0) { LO(2) = 0; } LEAN(119130) { LO(2) = 0; } LEAN(118a50) { LO(2) = 0; } LEAN(119ed0) { LO(2) = 1; } LEAN(119e80) { LO(2) = 1; }
static uint8_t g_iop[2 << 20]; // the sound processor's memory, only used as a stopover for samples
static uint32_t sifDma(uint32_t list, uint32_t n) { static uint32_t id = 1; for (uint32_t i = 0; i < n && i < 32; ++i) { const uint32_t *e = (const uint32_t *)(g_ram + (list & 0x1ffffff) + i * 16); const uint32_t o = e[1] & 0x1fffff, k = std::min<uint32_t>(e[2], sizeof g_iop - o); if ((e[0] & 0x1ffffff) + k <= 0x2000000) memcpy(g_iop + o, g_ram + (e[0] & 0x1ffffff), k); } return ++id; }
LEAN(119778) { static int id = 1; RETV(++id); } LEAN(1199a0) { static int id = 1; RETV(++id); }
LEAN(118ad8) { static uint32_t p = 0x100000; const uint32_t o = p; p += (A(4) + 0xff) & ~0xffu; if (p > 0x1f0000) p = 0x100000; RETV(o); }
LEAN(114508) { G32(A(4) + 36) = 1; LO(2) = 0; }
LEAN(1146e8) { static std::map<uint64_t, int> seen; const uint32_t end = A(11); if (!seen[((uint64_t)A(4) << 32) | A(5)]++) hostLog("rpc client %x fn %x send %x recv %x end %x", A(4), A(5), A(8), A(10), end); if (A(9) && A(10)) memset(ram + (A(9) & 0x1ffffff), 0, A(10)); const uint32_t arg = *(a_u32 *)(ram + ((uint32_t)LO(29) & 0x1ffffff)); LO(2) = 0; if (end) callInt(end, arg); }
LEAN(110bd0) { LO(2) = 0; } LEAN(110b40) { RETV(-1); } static uint32_t sifDma(uint32_t list, uint32_t n); LEAN(110b60) { RETV(sifDma(A(4), A(5))); }
LEAN(11ca90) { LO(2) = 0; }
LEAN(11cb40) { const uint32_t o = A(5) & 0x1fffff, n = std::min<uint32_t>(A(6), sizeof g_iop - o); memcpy(g_iop + o, P(4), n); RETV(A(6)); }
LEAN(11cbe8)
{
    const uint32_t c = A(5), a0 = A(6), a1 = A(7); uint32_t v = 0; static std::map<uint32_t, int> seen; if (seen[c]++ < 6) hostLog("sound command %x: %x %x %x %x %x", c, a0, a1, A(8), A(9), A(10));
    if (getenv("SNDLOG") && c != 0x80f0 && c != 0x8060) { char b[400]; int l = snprintf(b, sizeof b, "S %x %x %x %x %x %x", c, a0, a1, A(8), A(9), A(10)); if (c == 0x81c0) { const uint32_t *e = (const uint32_t *)(P(6) + 8); for (uint32_t i = 0; i < a1 && i < 8; ++i) l += snprintf(b + l, sizeof b - l, " [%x=%x]", e[i * 2], e[i * 2 + 1]); } hostLog("%s", b); }
    switch (c)
    {
    case 0x8010: spuSetParam(a0, a1); break; case 0x8020: v = spuGetParam(a0); break; case 0x8030: spuSetSwitch(a0, a1); break; case 0x8040: v = spuGetSwitch(a0); break; case 0x8050: spuSetAddr(a0, a1); break; case 0x8060: v = spuGetAddr(a0); break;
    case 0x80d0: { const uint32_t src = A(8) & 0x1fffff, n = std::min<uint32_t>(A(10), sizeof g_iop - src); spuWrite(A(9), g_iop + src, n); v = n; break; } case 0x80f0: v = 1; break; // transfers finish at once
    case 0x81c0: { const uint8_t *e = P(6) + 8; for (uint32_t i = 0; i < a1 && i < 64; ++i, e += 8) { const uint32_t f = *(const uint16_t *)e, r = *(const uint16_t *)(e + 2), x = *(const uint32_t *)(e + 4); if (f == 1) spuSetParam(r, x); else if (f == 2) spuSetSwitch(r, x); else if (f == 3) spuSetAddr(r, x); } break; }
    }
    RETV(v);
}
// ---- pads ----
LEAN(120298) { LO(2) = 1; } LEAN(1206f0) { LO(2) = 1; } LEAN(120bb8) { RETV((A(4) == 0 && A(5) == 0) ? 6 : 0); } LEAN(120d20) { LO(2) = 0; } LEAN(121118) { LO(2) = 1; } LEAN(1211d0) { LO(2) = 1; }
LEAN(120fe0) { const uint32_t m = A(6); const int i = (int)A(7); if (A(4) || A(5)) RETV(0); RETV(m == 1 || m == 2 ? 7 : m == 4 ? (i == -1 ? 1 : i == 0 ? 7 : 0) : 0); }
static uint32_t g_mvAsk = 0u - 1000; LEAN(120b40) { if (A(4) || A(5)) RETV(0); uint8_t *d = P(6); memset(d, 0, 32); uint8_t s[4] = {128, 128, 128, 128}; uint32_t b = rtPad(&s[2], &s[3], &s[0], &s[1]); { const uint32_t v = g_vsyncs; if (v - g_mvAsk < 4 && (v & 31) < 6) b |= 8; } d[1] = 0x73; d[2] = (uint8_t)~b; d[3] = (uint8_t)~(b >> 8); memcpy(d + 4, s, 4);
    static const uint8_t bit[12] = {5, 7, 4, 6, 12, 13, 14, 15, 10, 8, 11, 9}; for (int i = 0; i < 12; ++i) d[8 + i] = b >> bit[i] & 1 ? 255 : 0; LO(2) = 32; }
// ---- movies: played from converted files; without the files START is pressed for the player so the game moves on ----
static uint32_t g_mvSeen, g_mvPics; static int g_mvW = 640, g_mvH = 448; static bool g_mvEnd, g_mvFile, g_mvTried;
LEAN(10b250) { LO(2) = 1; } LEAN(10a6a8) { g_mvW = 640; g_mvH = 448; if (g_mvSector) g_mvLast = g_mvSector; g_mvSector = 0; g_mvSeen = 0; g_mvPics = 0; g_mvEnd = g_mvFile = g_mvTried = false; vidClose(); LO(2) = 0; } LEAN(10b4c0) { LO(2) = 0; } LEAN(10f940) { LO(2) = 0; } LEAN(10b308)
{ ++mv_data; // movie data already in memory (the looping menu background): recognised by its size
    const uint32_t n = A(6); if (A(5) && n > 4096 && n < 0x1000000 && (*(uint32_t *)P(5) == 0xba010000u || *(uint32_t *)P(5) == 0xb3010000u)) { const uint32_t id = 0x80000000u | n; for (uint32_t i = 0; i < 4096; ++i) { const uint8_t *q = P(5) + i; if (!q[0] && !q[1] && q[2] == 1 && q[3] == 0xb3) { g_mvW = (q[4] << 4 | q[5] >> 4); g_mvH = (q[5] & 15) << 8 | q[6]; g_mvW = (g_mvW + 15) & ~15; g_mvH = (g_mvH + 15) & ~15; break; } } if (g_mvSector != id) { g_mvSector = id; hostLog("movie in memory: %u bytes, %dx%d", n, g_mvW, g_mvH);
        if (const char *d = getenv("MOVDUMP")) { char p[256]; snprintf(p, sizeof p, "%s/%x.mpg", d, id); if (FILE *f = fopen(p, "wb")) { fwrite(P(5), 1, n, f); fclose(f); } } } } LO(2) = 0;
} LEAN(10b3e8) { ++mv_reset; g_mvEnd = g_mvTried = false; LO(2) = 0; }
LEAN(10b348)
{ ++mv_get; // give me the next picture
    // the picture can be asked for before the disc read that tells which movie it is: wait for that
    if (!g_mvTried && !g_mvSector) { int w = 0; while (!g_mvSector && w < 180) { waitVsync(); ++w; } hostLog("movie known after %d pictures: %x", w, g_mvSector); if (!g_mvSector) g_mvSector = g_mvLast; }
    if (!g_mvTried) { g_mvTried = true; g_mvFile = g_mvSector && vidOpen(g_mvSector, g_mvW, g_mvH); }
    if (g_mvFile ? !vidNext() : (g_mvEnd || !g_mvSeen)) { g_mvEnd = true; RETV(-1); }
    if (g_mvFile) vidTarget(P(5), A(6));
    uint32_t *m = (uint32_t *)P(4); m[0] = g_mvW; m[1] = g_mvH; m[2] = g_mvPics++; LO(2) = 0;
}
LEAN(10b468) { ++mv_end; if (g_mvTried && !g_mvFile) g_mvAsk = g_vsyncs; LO(2) = g_mvEnd; }
LEAN(10f540) { ++mv_feed; ++g_mvSeen; if (!g_mvFile) for (uint32_t i = 0, n = std::min(A(6), 4096u); i + 4 <= n; i += 4) if (!memcmp(P(5) + i, "\0\0\1\xb9", 4)) g_mvEnd = true; LO(2) = A(6); }
// ---- C library ----
static uint64_t g_rand = 1; LEAN(12b040) { g_rand = g_rand * 6364136223846793005ull + 1; LO(2) = (g_rand >> 32) & 0x7fffffff; }
LEAN(12afd8) { static int c; const char *f = (const char *)P(4); if (c++ < 200) hostLog("printf (ra %x): %s | %s", A(31), f, strstr(f, "%s") ? (const char *)P(5) : ""); LO(2) = 0; }
LEAN(128f90) { for (int i = 0; i < 16; ++i) G32(0xF1000 + i * 4) = 0xF1080; memcpy(ram + 0xF1080, ".", 2); LO(2) = 0xF1000; } // number formatting: decimal point
LEAN(129ad8) { if (!A(6)) RETV(0); const uint8_t c = *P(6); if (!A(7)) RETV(-2); if (A(5)) G32(A(5)) = c; LO(2) = c != 0; } // one character of plain text
LEAN(102070) { hostLog("game threw an exception"); longjmp(g_cur->out, 1); }

void rtBoot()
{
    g_ram = (uint8_t *)aligned_alloc(4096, 0x2004000); memset(g_ram, 0, 0x2004000); g_spad = g_ram + 0x2000000;
#define X(a) g_tab[0x##a >> 2] = lean_##a;
#include "gen/lean_table.inc"
#undef X
#define N(a) g_tab[0x##a >> 2] = native_##a;
#include "native_table.inc"
#undef N
    hostAudio(spuMix); irq();
#ifdef __vita__
    hostThread("wpr_irq", 4, 0, 256 * 1024, irqLoop);
    if (FILE *f = fopen([] { static char p[200]; snprintf(p, sizeof p, "%s/stress", hostDir()); return p; }(), "r")) { fclose(f); hostLog("stress test: threads may change places every 500 us"); Thread *t = new Thread; t->id = 9999; t->prio = t->prio0 = 0; t->state = WAIT; t->started = true; t->waitSema = -9; g_poked = t; g_thr[9999] = t; hostThread("guest_stress", 0, 0, 64 * 1024, [t] { threadMain(t); }); hostThread("wpr_stress", 4, 1, 16 * 1024, [] { for (;;) { hostSleepUs(500); g_poke = true; irq().post(); g_event.post(); } }); }
#endif
    gsGo(); gsIdle(); hostThread("wpr_gs", 3, 2, 256 * 1024, [] { gsWorker(); });
    char p[256]; snprintf(p, sizeof p, "%sSLUS_217.02", hostDir()); FILE *f = fopen(p, "rb"); if (!f) { hostLog("cannot open %s", p); return; }
    uint8_t eh[0x54]; if (fread(eh, 1, sizeof eh, f) != sizeof eh) { fclose(f); return; } uint32_t ph; uint16_t n; memcpy(&ph, eh + 0x1c, 4); memcpy(&n, eh + 0x2c, 2);
    for (int i = 0; i < n; ++i) { uint32_t h[8]; fseek(f, ph + i * 32, SEEK_SET); if (fread(h, 1, 32, f) != 32) break; if (h[0] == 1 && h[4]) { fseek(f, h[1], SEEK_SET); if (fread(g_ram + (h[2] & 0x1ffffff), 1, h[4], f) != h[4]) hostLog("short program read"); } }
    fclose(f); memset(g_ram + BSS0, 0, BSS1 - BSS0); g_brk = BSS1; hostThread("disc", 1, 1, 64 * 1024, ioLoop); g_t0Base = hostUs();
    // The entry code clears registers, sets up stack and heap, then calls main (0x1002F0). Main thread: stack at the top of memory, priority 1.
    const int id = createThread(0x1002F0, HEAP_END, 0x20000, GP, 1); Thread *t = g_thr[id]; t->state = RUN; t->started = true; g_cur = t; t->go.post();
}
