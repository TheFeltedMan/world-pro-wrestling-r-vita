#include "video.h"
#include "os.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/videodec.h>
std::atomic<uint8_t *> vid_frame{nullptr}; std::atomic<uint32_t> vid_us{0}, vid_n{0}; int vid_w = 640, vid_h = 448;
// The worker (own thread, core 1) reads and decodes ahead, so a slow card read never holds up the game.
// The game keeps up to four pictures itself and the GPU may still show an older one: seven slots, at most AHEAD decoded early.
static const int PICS = 7, AHEAD = 2;
static const int W = 640, H = 448, PIC = W * H * 4, ES = 512 * 1024; static uint8_t *pics, *es; static SceAvcdecCtrl dec; static bool ready, broken; static FILE *f; static uint8_t *buf; static size_t have, at; static bool eof;
static std::mutex m; static HostSem work, done; static std::atomic<uint32_t> made{0}, taken{0}; static std::atomic<bool> ended{true}; static bool worker;
static const size_t BUF = 2 << 20; static uint32_t cur; static bool whole; // whole: a short loop, kept in memory
static void *phys(const char *n, size_t size, SceKernelMemBlockType t) { size = (size + 0xfffff) & ~0xfffffu; const SceUID u = sceKernelAllocMemBlock(n, t, size, nullptr); void *p = nullptr; if (u < 0) { hostLog("video memory %u KB: %08x", (unsigned)(size >> 10), u); return nullptr; } sceKernelGetMemBlockBase(u, &p); return p; }
static bool start()
{
    if (ready || broken) return ready; broken = true; SceVideodecQueryInitInfoHwAvcdec ii; memset(&ii, 0, sizeof ii); ii.size = sizeof ii; ii.horizontal = W; ii.vertical = H; ii.numOfRefFrames = 3; ii.numOfStreams = 1; int r = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &ii); if (r < 0) { hostLog("video decoder start: %08x", r); return false; }
    SceAvcdecQueryDecoderInfo q = {W, H, 3}; SceAvcdecDecoderInfo di = {0}; r = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC, &q, &di); if (r < 0) { hostLog("video decoder size: %08x", r); return false; }
    memset(&dec, 0, sizeof dec); dec.frameBuf.size = di.frameMemSize; dec.frameBuf.pBuf = phys("wpr_dec", di.frameMemSize, SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW); pics = (uint8_t *)phys("wpr_pics", PIC * PICS + ES, SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW); if (!dec.frameBuf.pBuf || !pics) return false; es = pics + PIC * PICS;
    r = sceAvcdecCreateDecoder(SCE_VIDEODEC_TYPE_HW_AVCDEC, &dec, &q); if (r < 0) { hostLog("video decoder create: %08x", r); return false; } r = sceGxmMapMemory(pics, (PIC * PICS + 0xfffff) & ~0xfffffu, SCE_GXM_MEMORY_ATTRIB_READ); if (r < 0) { hostLog("video memory map: %08x", r); return false; }
    buf = (uint8_t *)malloc(BUF); hostLog("video decoder ready, %u KB", (unsigned)(di.frameMemSize >> 10) + (PIC * PICS + ES) / 1024); broken = false; return ready = true;
}
static void fill(size_t want) { if (whole) return; if (at > BUF / 2) { memmove(buf, buf + at, have - at); have -= at; at = 0; } while (!eof && want && have < BUF) { const size_t n = fread(buf + have, 1, want < BUF - have ? want : BUF - have, f); if (!n) { eof = true; break; } have += n; want -= n; } }
static size_t nextAud(size_t from) { for (size_t i = from; i + 5 < have; ++i) { const uint8_t *p = (const uint8_t *)memchr(buf + i, 0, have - i); if (!p) break; i = p - buf; if (i + 5 < have && !p[1] && !p[2] && p[3] == 1 && (p[4] & 31) == 9) return i; } return have; } // each picture starts with a marker
// ---- the movie's sound track: the disc's own PS2 ADPCM, 48 kHz stereo, 1024 bytes of left then 1024 of right; read by the worker, decoded by the sound thread ----
static const uint32_t RING = 128 * 1024; static uint8_t *ring; static FILE *sf; static std::mutex sm; static std::atomic<uint32_t> sIn{0}, sOut{0}; static std::atomic<int> asked{0}; static std::atomic<uint64_t> lastAsk{0}; static int16_t pcm[2][1792]; static int pcmAt = 1792; static int hist[2][2];
static void sndOpen(uint32_t sector) { std::lock_guard<std::mutex> l(sm); if (sf) fclose(sf); char p[128]; snprintf(p, sizeof p, "%smovies/%x.adp", hostDir(), (unsigned)sector); sf = fopen(p, "rb"); if (sf) setvbuf(sf, nullptr, _IONBF, 0); if (sf && !ring) ring = (uint8_t *)malloc(RING); sIn = 0; sOut = 0; asked = 0; pcmAt = 1792; memset(hist, 0, sizeof hist); if (sf) hostLog("movie sound track %x", (unsigned)sector); }
static void sndFill() { if (!sf || !ring) return; while (RING - (sIn - sOut) >= 16384) { const size_t n = fread(ring + sIn % RING, 1, 16384, sf); sIn += (uint32_t)(n & ~2047u); if (n < 16384) { fclose(sf); sf = nullptr; break; } } }
void vidMix(int16_t *out, int n)
{ // starts when the first picture is shown (the game keeps three in hand) and stops when the game no longer asks for pictures
    if (asked < 4 || hostUs() - lastAsk > 250000 || !sm.try_lock()) return;
    for (int i = 0; i < n; ++i)
    {
        if (pcmAt >= 1792)
        {
            if (sIn - sOut < 2048) break; static const int F[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}}; const uint8_t *b = ring + sOut % RING;
            for (int c = 0; c < 2; ++c) { int s1 = hist[c][0], s2 = hist[c][1]; int16_t *o = pcm[c]; for (int k = 0; k < 64; ++k, b += 16) { const int sh = (b[0] & 15) > 12 ? 12 : b[0] & 15, fi = (b[0] >> 4) > 4 ? 4 : b[0] >> 4; for (int j = 0; j < 28; ++j) { const int nib = j & 1 ? b[2 + j / 2] >> 4 : b[2 + j / 2] & 15; int s = ((int16_t)(nib << 12) >> sh) + ((s1 * F[fi][0] + s2 * F[fi][1] + 32) >> 6); s = s < -32768 ? -32768 : s > 32767 ? 32767 : s; s2 = s1; s1 = s; *o++ = (int16_t)s; } } hist[c][0] = s1; hist[c][1] = s2; }
            sOut += 2048; pcmAt = 0;
        }
        for (int c = 0; c < 2; ++c) { const int v = out[i * 2 + c] + pcm[c][pcmAt]; out[i * 2 + c] = (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); } ++pcmAt;
    }
    sm.unlock();
}
static long len;
// The video hardware takes a while to start: done while the game itself is loading.
void vidWarm() { if (!worker) { worker = true; hostThread("wpr_movie", 3, 1, 64 * 1024, [] { extern void vidWork(); { std::lock_guard<std::mutex> l(m); const uint64_t t = hostUs(); start(); hostLog("video hardware started in %u ms", (unsigned)((hostUs() - t) / 1000)); } vidWork(); }); } }
bool vidOpen(uint32_t sector, int w, int h)
{ const uint64_t t0 = hostUs(); struct Say { uint64_t t; ~Say() { const unsigned u = (unsigned)(hostUs() - t); if (u > 30000) hostLog("opening the movie took %u ms", u / 1000); } } say{t0};
    { std::lock_guard<std::mutex> l(m); taken = made.load(); if (w > W || h > H || w < 16 || h < 16) { hostLog("movie %x has an odd size: %dx%d", (unsigned)sector, w, h); return false; } vid_w = w; vid_h = h;
      if (f && whole && cur == sector) { at = 0; ended = false; }
      else
      {
          if (f) fclose(f); f = nullptr; ended = true; char p[128]; snprintf(p, sizeof p, "%smovies/%x.264", hostDir(), (unsigned)sector); f = fopen(p, "rb"); if (!f) { hostLog("no movie file %s", p); return false; } setvbuf(f, nullptr, _IONBF, 0);
          if (!start()) { fclose(f); f = nullptr; return false; } have = at = 0; eof = whole = false; cur = sector; fseek(f, 0, SEEK_END); len = ftell(f); rewind(f); ended = false; hostLog("movie %x", (unsigned)sector); sndOpen(sector);
      } }
    if (!worker) { worker = true; hostThread("wpr_movie", 3, 1, 64 * 1024, [] { extern void vidWork(); vidWork(); }); } work.post(); return true;
}
// Decodes one picture into the next slot; false at the end of the movie.
static bool decodeOne()
{
    if (!have && !eof) fill(128 * 1024); // enough for the first pictures; the rest comes in with the pictures
    const uint64_t t = hostUs();
    for (;;)
    {
        if ((have - at < 600 * 1024 || len < (long)BUF) && !eof) { fill(64 * 1024); if (have >= (size_t)len && len < (long)BUF) { whole = true; eof = true; } } /* a little with every picture; short movies stay in memory */ if (at >= have) return false; const size_t e = nextAud(at + 4), n = e - at; if (n > (size_t)ES) { hostLog("movie picture too large: %u", (unsigned)n); return false; } memcpy(es, buf + at, n); at = e;
        uint8_t *to = pics + PIC * (made.load() % PICS);
        SceAvcdecAu au; memset(&au, 0xff, sizeof au); au.es.pBuf = es; au.es.size = n; SceAvcdecPicture pic; memset(&pic, 0, sizeof pic); SceAvcdecPicture *pp = &pic; SceAvcdecArrayPicture ap = {0, 1, &pp}; pic.size = sizeof pic; pic.frame.pixelType = SCE_AVCDEC_PIXELFORMAT_RGBA8888; pic.frame.framePitch = vid_w; pic.frame.frameWidth = vid_w; pic.frame.frameHeight = vid_h; pic.frame.opt.rgba.alpha = 0x80; pic.frame.pPicture[0] = to;
        const int r = sceAvcdecDecode(&dec, &au, &ap); if (r < 0) { static int c; if (c++ < 10) hostLog("video decode: %08x (%u bytes)", r, (unsigned)n); continue; }
        if (ap.numOfOutput) { vid_us += (uint32_t)(hostUs() - t); ++vid_n; ++made; return true; }
    }
}
void vidWork()
{
    for (;;)
    {
        bool idle; { std::lock_guard<std::mutex> l(m); idle = !f || ended || made - taken >= (uint32_t)AHEAD; if (!idle && !decodeOne()) ended = true; sndFill(); } // the lock is let go between pictures
        if (idle) work.wait(); else done.post();
    }
}
bool vidNext()
{
    const uint64_t t = hostUs(); bool late = false; lastAsk = t; ++asked;
    while (made == taken) { if (!f || ended) { if (made != taken) break; return false; } late = true; done.wait(); }
    vid_frame = pics + PIC * (taken.load() % PICS); ++taken; work.post();
    if (late) { const uint64_t w = hostUs() - t; static int c; if (w > 4000 && c++ < 40) hostLog("[CPU-bound] game waited %u us for a movie picture", (unsigned)w); }
    return true;
}
struct Target { const uint8_t *lo, *hi; uint8_t *pic; unsigned at; }; extern std::atomic<uint32_t> g_vsyncs; static Target targets[4]; static int tgt;
// The game reuses a movie's memory afterwards (a table of the swirl landed there), so the address of one picture proves nothing. Whoever sends a list (rt.cpp) looks at runs:
// two or more tiles one after the other are the movie, a single one is something else and is copied, so that its address is no longer in here.
extern std::atomic<unsigned> vid_reused; std::atomic<unsigned> vid_reused{0};
void vidTarget(const uint8_t *to, uint32_t n) { for (Target &t : targets) if (t.lo == to) { t.hi = to + n * 1024; t.pic = vid_frame; t.at = g_vsyncs; return; } targets[tgt] = {to, to + n * 1024, vid_frame, g_vsyncs}; tgt = (tgt + 1) & 3; }
bool vidIn(const uint8_t *d) { for (const Target &t : targets) if (t.pic && d >= t.lo && d < t.hi && !((d - t.lo) & 1023)) return true; return false; }
uint8_t *vidFind(const uint8_t *d, bool &first) { for (const Target &t : targets) if (t.pic && d >= t.lo && d < t.hi) { first = d == t.lo; return t.pic; } return nullptr; }
void vidClose() { std::lock_guard<std::mutex> l(m); ended = true; taken = made.load(); if (f) fclose(f); f = nullptr; vid_frame = nullptr; for (Target &t : targets) t = {}; }
