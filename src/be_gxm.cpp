#include <cmath>
#include <atomic>
#include <arm_neon.h>
#include <vector>
#include <map>
// Vita renderer: native sceGxm. Triangles, two blend modes, palette textures used directly by the GPU.
#include "rt.h"
#include "gs.h"
#include "video.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <vitashark.h>
static const int W = 960, H = 544, STRIDE = 960, FRAMES = 4; static const size_t VBYTES = 2 << 20, TBYTES = 6 << 20;
unsigned gx_mainMem = 0, gx_vramMem = 0;
static void check(int r, const char *w) { if (r < 0) hostLog("gxm: %s failed %08x", w, r); }
static void *gpuAlloc(bool vram, size_t size, int attr, SceUID *out = nullptr)
{
    const size_t al = vram ? 256 * 1024 : 4096; size = (size + al - 1) & ~(al - 1); (vram ? gx_vramMem : gx_mainMem) += size;
    const SceUID u = sceKernelAllocMemBlock("wpr_gpu", vram ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, nullptr); void *p = nullptr; if (u < 0) { hostLog("gpu memory %u failed %08x", (unsigned)size, u); return nullptr; }
    sceKernelGetMemBlockBase(u, &p); check(sceGxmMapMemory(p, size, (SceGxmMemoryAttribFlags)attr), "map"); if (out) *out = u; return p;
}
static void *usseAlloc(bool frag, size_t size, unsigned *off) { size = (size + 4095) & ~4095u; const SceUID u = sceKernelAllocMemBlock("wpr_usse", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, nullptr); void *p = nullptr; sceKernelGetMemBlockBase(u, &p); check(frag ? sceGxmMapFragmentUsseMemory(p, size, off) : sceGxmMapVertexUsseMemory(p, size, off), "usse"); gx_mainMem += size; return p; }
static const int RW = SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE;

struct V { float x, y, z, s, t, q; uint32_t rgba, pad; };
static SceGxmContext *ctx; static SceGxmRenderTarget *rtgt; static SceGxmColorSurface color[FRAMES]; static SceGxmDepthStencilSurface depth; static SceGxmSyncObject *sync[FRAMES]; static void *cbuf[FRAMES]; static SceGxmNotification note[FRAMES];
// Stopwatch for the busy parts: a call costs about a microsecond and there are thousands per picture, so it is only switched on for measuring.
#ifdef MEASURE
static inline uint64_t tick() { return hostUs(); }
#else
static inline uint64_t tick() { return 0; }
#endif
static V *vbuf[FRAMES]; static uint8_t *thalf[2], *tcur; static int tside; static const size_t THALF = 24 << 20;
// The GPU's texture memory is uncached and very slow to read back, so an ordinary copy of the pictures in it is kept next to it. rdp() gives the fast copy of an address.
static uint8_t *mir[2]; static uint8_t *rdp(uint8_t *p) { for (int s = 0; s < 2; ++s) if (p >= thalf[s] && p < thalf[s] + THALF) return mir[s] + (p - thalf[s]); return p; }
 static uint16_t *indices; static size_t vpos, tpos; static int back = 0, front = FRAMES - 1; static bool inScene = false;
static SceGxmShaderPatcher *patcher; static SceGxmVertexProgram *vprog; static SceGxmFragmentProgram *fprog[2][2][3]; // [textured][alpha test][blend: none, normal, add]
static const SceGxmProgramParameter *uXf, *uUv, *uRef; static const SceGxmProgram *gpV, *gpTex, *gpTexT, *gpCol;

// Colours leave the PS2 scaled so that 0x80 means 1.0. Colours are lowp/half: 8-bit data needs no more. Coordinates stay highp.
static const char *VS = "void main(float3 pos, float3 stq, float4 col, uniform float4 xf, uniform float4 uvs, out float4 oP : POSITION, out float3 oT : TEXCOORD0, out half4 oC : COLOR0) { oP = float4(pos.xy * xf.xy + xf.zw, pos.z, 1.0); oT = float3(stq.xy * uvs.xy, stq.z); oC = col; }";
static const char *FS_TEX = "half4 main(float3 T : TEXCOORD0, half4 C : COLOR0, uniform sampler2D tex) : COLOR { half4 c = tex2Dproj(tex, T) * C * 1.9921875h; c.a *= 1.9921875h; return c; }";
static const char *FS_TEXT = "half4 main(float3 T : TEXCOORD0, half4 C : COLOR0, uniform sampler2D tex, uniform float ref) : COLOR { half4 c = tex2Dproj(tex, T) * C * 1.9921875h; if (c.a < ref) discard; c.a *= 1.9921875h; return c; }";
static const char *FS_COL = "half4 main(half4 C : COLOR0) : COLOR { C.a *= 1.9921875h; return C; }";
static bool sharkUp = false;
static void sharkLog(const char *m, shark_log_level l, int line) { hostLog("shader: line %d: %s", line, m); }
static const SceGxmProgram *shader(const char *name, const char *src, bool vertex)
{ // compiled once by the Vita's own compiler, then kept on the memory card
    char p[128]; uint32_t h = 2166136261u; for (const char *s = src; *s; ++s) h = (h ^ (uint8_t)*s) * 16777619u; snprintf(p, sizeof p, "%sshader_%s_%08x.gxp", hostDir(), name, (unsigned)h);
    if (FILE *f = fopen(p, "rb")) { fseek(f, 0, SEEK_END); const long n = ftell(f); rewind(f); void *m = memalign(16, n); const bool ok = fread(m, 1, n, f) == (size_t)n; fclose(f); if (ok) return (const SceGxmProgram *)m; }
    if (!sharkUp) { sharkUp = true; const int r = shark_init("ur0:data/libshacccg.suprx"); if (r < 0) { hostLog("shader compiler: %08x", r); return nullptr; } shark_install_log_cb(sharkLog); shark_set_warnings_level(SHARK_WARN_LOW); }
    uint32_t size = strlen(src); SceGxmProgram *g = shark_compile_shader_extended(src, &size, vertex ? SHARK_VERTEX_SHADER : SHARK_FRAGMENT_SHADER, SHARK_OPT_FAST, SHARK_ENABLE, SHARK_ENABLE, SHARK_ENABLE); if (!g) { hostLog("shader %s did not compile", name); return nullptr; }
    void *m = memalign(16, size); memcpy(m, g, size); shark_clear_output(); if (FILE *f = fopen(p, "wb")) { fwrite(m, 1, size, f); fclose(f); } hostLog("shader %s compiled, %u bytes", name, (unsigned)size); return (const SceGxmProgram *)m;
}
struct Swap { void *addr; };
// After a hiccup two pictures can be waiting to be shown. Without help it stays that way and every later picture waits a whole refresh; so the older one is passed over once.
static std::atomic<unsigned> g_queued{0}, g_shown{0}, g_skipped{0};
static void swapCb(const void *d) { SceDisplayFrameBuf fb; memset(&fb, 0, sizeof fb); fb.size = sizeof fb; fb.base = ((const Swap *)d)->addr; fb.pitch = STRIDE; fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8; fb.width = W; fb.height = H; sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME); if (g_queued.load() - g_shown.load() > 1) ++g_skipped; else sceDisplayWaitVblankStart(); ++g_shown; }
static void *patcherAlloc(void *, SceSize n) { return malloc(n); } static void patcherFree(void *, void *p) { free(p); }
bool gxInit()
{
    SceGxmInitializeParams ip; memset(&ip, 0, sizeof ip); ip.displayQueueMaxPendingCount = 2; ip.displayQueueCallback = swapCb; ip.displayQueueCallbackDataSize = sizeof(Swap); ip.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE; int r = sceGxmInitialize(&ip); check(r, "initialize"); if (r < 0) return false; gx_mainMem += ip.parameterBufferSize;
    unsigned fo, vo, pfo; SceGxmContextParams cp; memset(&cp, 0, sizeof cp); cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE; cp.hostMem = malloc(cp.hostMemSize); cp.vdmRingBufferMemSize = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE; cp.vdmRingBufferMem = gpuAlloc(false, cp.vdmRingBufferMemSize, SCE_GXM_MEMORY_ATTRIB_READ); cp.vertexRingBufferMemSize = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE; cp.vertexRingBufferMem = gpuAlloc(false, cp.vertexRingBufferMemSize, SCE_GXM_MEMORY_ATTRIB_READ);
    cp.fragmentRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE; cp.fragmentRingBufferMem = gpuAlloc(false, cp.fragmentRingBufferMemSize, SCE_GXM_MEMORY_ATTRIB_READ); cp.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE; cp.fragmentUsseRingBufferMem = usseAlloc(true, cp.fragmentUsseRingBufferMemSize, &fo); cp.fragmentUsseRingBufferOffset = fo; r = sceGxmCreateContext(&cp, &ctx); check(r, "context"); if (r < 0) return false;
    SceGxmRenderTargetParams rp; memset(&rp, 0, sizeof rp); rp.width = W; rp.height = H; rp.scenesPerFrame = 1; rp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE; rp.driverMemBlock = -1; check(sceGxmCreateRenderTarget(&rp, &rtgt), "render target");
    volatile unsigned *nr = sceGxmGetNotificationRegion(); for (int i = 0; i < FRAMES; ++i) { cbuf[i] = gpuAlloc(true, STRIDE * H * 4, RW); memset(cbuf[i], 0, STRIDE * H * 4); check(sceGxmColorSurfaceInit(&color[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, STRIDE, cbuf[i]), "color"); check(sceGxmSyncObjectCreate(&sync[i]), "sync"); vbuf[i] = (V *)gpuAlloc(false, VBYTES, SCE_GXM_MEMORY_ATTRIB_READ); if (i < 2) { thalf[i] = (uint8_t *)gpuAlloc(false, THALF, SCE_GXM_MEMORY_ATTRIB_READ); if (!i) tcur = thalf[0]; void *mp = nullptr; const SceUID mu = sceKernelAllocMemBlock("wpr_mirror", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, THALF, nullptr); if (mu >= 0) sceKernelGetMemBlockBase(mu, &mp); else hostLog("[RAM-bound] no room for the fast copy of the pictures: %08x", mu); mir[i] = mp ? (uint8_t *)mp : thalf[i]; } note[i].address = nr + i; note[i].value = 0; *note[i].address = 0; }
    const int dw = (W + 31) & ~31, dh = (H + 31) & ~31; void *dm = gpuAlloc(true, dw * dh * 4, RW); check(sceGxmDepthStencilSurfaceInit(&depth, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, dw, dm, nullptr), "depth"); sceGxmDepthStencilSurfaceSetBackgroundDepth(&depth, 0.0f); // the PS2 test is "nearer or equal is larger"
    indices = (uint16_t *)gpuAlloc(false, 65536 * 2, SCE_GXM_MEMORY_ATTRIB_READ); for (int i = 0; i < 65536; ++i) indices[i] = (uint16_t)i;
    SceGxmShaderPatcherParams pp; memset(&pp, 0, sizeof pp); pp.hostAllocCallback = patcherAlloc; pp.hostFreeCallback = patcherFree; pp.bufferMemSize = 64 * 1024; pp.bufferMem = gpuAlloc(false, pp.bufferMemSize, RW); pp.vertexUsseMemSize = 64 * 1024; pp.vertexUsseMem = usseAlloc(false, pp.vertexUsseMemSize, &vo); pp.vertexUsseOffset = vo; pp.fragmentUsseMemSize = 64 * 1024; pp.fragmentUsseMem = usseAlloc(true, pp.fragmentUsseMemSize, &pfo); pp.fragmentUsseOffset = pfo; check(sceGxmShaderPatcherCreate(&pp, &patcher), "patcher");
    gpV = shader("v", VS, true); gpTex = shader("tex", FS_TEX, false); gpTexT = shader("texa", FS_TEXT, false); gpCol = shader("col", FS_COL, false); if (sharkUp) shark_end(); if (!gpV || !gpTex || !gpTexT || !gpCol) return false;
    SceGxmShaderPatcherId iv, it, ita, ic; sceGxmShaderPatcherRegisterProgram(patcher, gpV, &iv); sceGxmShaderPatcherRegisterProgram(patcher, gpTex, &it); sceGxmShaderPatcherRegisterProgram(patcher, gpTexT, &ita); sceGxmShaderPatcherRegisterProgram(patcher, gpCol, &ic);
    SceGxmVertexAttribute a[3]; memset(a, 0, sizeof a); const char *an[3] = {"pos", "stq", "col"}; for (int i = 0; i < 3; ++i) { a[i].offset = i * 12; a[i].format = i == 2 ? SCE_GXM_ATTRIBUTE_FORMAT_U8N : SCE_GXM_ATTRIBUTE_FORMAT_F32; a[i].componentCount = i == 2 ? 4 : 3; const SceGxmProgramParameter *q = sceGxmProgramFindParameterByName(gpV, an[i]); if (!q) { hostLog("no attribute %s", an[i]); return false; } a[i].regIndex = sceGxmProgramParameterGetResourceIndex(q); }
    SceGxmVertexStream st; st.stride = sizeof(V); st.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT; check(sceGxmShaderPatcherCreateVertexProgram(patcher, iv, a, 3, &st, 1, &vprog), "vertex program");
    SceGxmBlendInfo b[3]; memset(b, 0, sizeof b); for (int i = 0; i < 3; ++i) { b[i].colorMask = SCE_GXM_COLOR_MASK_ALL; b[i].colorFunc = b[i].alphaFunc = i ? SCE_GXM_BLEND_FUNC_ADD : SCE_GXM_BLEND_FUNC_NONE; b[i].colorSrc = i ? SCE_GXM_BLEND_FACTOR_SRC_ALPHA : SCE_GXM_BLEND_FACTOR_ONE; b[i].colorDst = i == 1 ? SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : i == 2 ? SCE_GXM_BLEND_FACTOR_ONE : SCE_GXM_BLEND_FACTOR_ZERO; b[i].alphaSrc = SCE_GXM_BLEND_FACTOR_ONE; b[i].alphaDst = SCE_GXM_BLEND_FACTOR_ZERO; }
    for (int k = 0; k < 3; ++k) { const SceGxmBlendInfo *bi = k ? &b[k] : nullptr; check(sceGxmShaderPatcherCreateFragmentProgram(patcher, ic, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, bi, gpV, &fprog[0][0][k]), "colour program"); fprog[0][1][k] = fprog[0][0][k]; check(sceGxmShaderPatcherCreateFragmentProgram(patcher, it, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, bi, gpV, &fprog[1][0][k]), "texture program"); check(sceGxmShaderPatcherCreateFragmentProgram(patcher, ita, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, bi, gpV, &fprog[1][1][k]), "test program"); }
    uXf = sceGxmProgramFindParameterByName(gpV, "xf"); uUv = sceGxmProgramFindParameterByName(gpV, "uvs"); uRef = sceGxmProgramFindParameterByName(gpTexT, "ref"); return true;
}
// ---- pictures sent by the game: kept in the current frame's buffer, looked up by their PS2 address ----
struct Rec { uint32_t bp, psm; int w, h; uint8_t *data; uint32_t serial; uint32_t used, bytes, bw, hash, order; int blob; };
// The pixels themselves. The same picture is often sent to several places, or to one place in turns, so they are kept by where the game has them in its memory.
struct Blob { uint8_t *data; const uint8_t *src; uint32_t bytes, used, serial, part[4], hash; int w, h; uint32_t psm; int refs; uint32_t chk; }; extern unsigned gx_flips; static Blob blobs[4096]; static int blobNext; static uint16_t bySrc[8192]; static uint32_t liveBytes;
#define PX(r) ((r).blob >= 0 ? blobs[(r).blob].data : (r).data)
static void dropBlob(Blob &b) { if (b.data) liveBytes -= b.bytes; b.data = nullptr; b.src = nullptr; }
static int newBlob(uint8_t *d, uint32_t bytes, int w, int h, uint32_t psm, uint32_t used) { for (int k = 0; k < 4095; ++k) { blobNext = blobNext >= 4095 ? 1 : blobNext + 1; Blob &b = blobs[blobNext]; if (b.refs > 0) continue; if (b.data) { if (gx_flips - b.used < (k < 2048 ? 120u : 4u)) continue; dropBlob(b); } b = {d, nullptr, bytes, used, 0, {0, 0, 0, 0}, 0, w, h, psm, 0}; liveBytes += bytes; return blobNext; } return -1; } static Rec recs[0x4000]; static uint32_t g_serial = 0; static Rec pend; static int pendX, pendY; static uint32_t pendBw; static unsigned st_miss, st_region, st_full, st_other;
unsigned gx_flips;
struct Canvas { uint32_t bp; int w, h; uint32_t *px; }; static Canvas canvas; static uint32_t pal[256] __attribute__((aligned(64)));
uint8_t *beUploadBegin(uint32_t bp, uint32_t bw, uint32_t psm, int x, int y, int w, int h, size_t bytes)
{
    tpos = (tpos + 63) & ~63u; if (tpos + bytes + 64 > THALF) { ++st_full; return nullptr; } pend = {bp, psm, w, h, tcur + tpos, ++g_serial, gx_flips, (uint32_t)bytes, bw, 0x9e3779b9u * g_serial, 0, newBlob(tcur + tpos, bytes, w, h, psm, gx_flips)}; if (pend.blob < 0) { ++st_full; return nullptr; } blobs[pend.blob].serial = pend.serial; pendX = x; pendY = y; pendBw = bw; tpos += bytes; return rdp(pend.data);
}
// The game stores many 8- and 4-bit pictures as if they were 32-bit ones, which leaves their pixels in the PS2's own memory order.
// unshuffle() puts them back in reading order the first time such a picture is drawn.
static void setRec(const Rec &n) { Rec &r = recs[n.bp & 0x3fff]; ++blobs[n.blob].refs; if (r.data && r.blob >= 0) { Blob &b = blobs[r.blob]; if (--b.refs == 0 && !b.src) dropBlob(b); } r = n; }
static uint32_t g_up32; struct Der { uint32_t bp, psm, bw, sig; Rec r; }; static uint32_t owner[0x4000], st_same; // owner: which upload last wrote each 256-byte block
static uint32_t recId(const Rec &u) { return (u.hash ^ u.bp * 0x85ebca6bu ^ (u.w << 16 | u.bw)) | 1; }
static uint64_t st_own;
static void markOwner(const Rec &u, uint32_t id)
{ // every 256-byte block the picture really covers; the order of blocks inside a page depends on the format
    const bool t4 = u.psm == 0x14, t8 = u.psm == 0x13, c16 = u.psm == 2 || u.psm == 10, tall = t4 || c16; const int lbw = t4 ? 5 : t8 || c16 ? 4 : 3, lbh = t4 || t8 ? 4 : 3, lpw = t4 || t8 ? 7 : 6, lph = t4 ? 7 : t8 || c16 ? 6 : 5; const uint32_t ppr = std::max(1u, t4 || t8 ? u.bw >> 1 : u.bw); const uint64_t t0 = tick();
    // shifts only: the processor has no divide instruction and this runs some ten thousand times per picture
    static const uint8_t X0[8] = {0, 1, 4, 5, 16, 17, 20, 21}, X1[4] = {0, 2, 8, 10}, Y0[4] = {0, 2, 8, 10}, Y1[8] = {0, 1, 4, 5, 16, 17, 20, 21}; const uint8_t *rx = tall ? X1 : X0, *ry = tall ? Y1 : Y0; const int cols = (u.w + (1 << lbw) - 1) >> lbw, perl = lpw - lbw, per = 1 << perl, rowMask = (1 << (lph - lbh)) - 1;
    for (int y = 0, r = 0; y < u.h; y += 1 << lbh, ++r) { const uint32_t base = u.bp + (uint32_t)(r >> (lph - lbh)) * ppr * 32 + ry[r & rowMask]; int c = 0; uint32_t pg = base; for (; c + per <= cols; c += per, pg += 32) for (int k = 0; k < per; ++k) owner[(pg + rx[k]) & 0x3fff] = id; for (int k = 0; c < cols; ++c, ++k) owner[(pg + rx[k]) & 0x3fff] = id; }
    st_own += tick() - t0;
}
static bool fresh(const Rec &u) { return !u.bytes || owner[u.bp & 0x3fff] == recId(u); } // nothing newer was put on top of it
static uint32_t blockSig(uint32_t bp, uint32_t n) { uint32_t h = 17; for (uint32_t i = 0; i < n; ++i) h = (h ^ owner[(bp + i) & 0x3fff]) * 16777619u; return h; }
 static Der ders[128]; static int derNext; static std::vector<uint16_t> src32; static bool isSrc[0x4000]; static unsigned st_unsh;
static void noteUpload(const Rec &u)
{
    const uint32_t id = recId(u); markOwner(u, id); recs[u.bp & 0x3fff].order = ++g_up32;
    if (u.psm == 0 && u.w >= 8 && u.h >= 8 && u.bytes >= 2048 && !isSrc[u.bp & 0x3fff]) { isSrc[u.bp & 0x3fff] = true; src32.push_back(u.bp & 0x3fff); }
}
static bool g_perm; static uint8_t blkX[32], blkY[32]; static uint8_t perm8[256]; static uint16_t perm4[512];
static void permInit()
{ // block order inside a page, then pixel order inside a block, both as offsets into an 8x8 block of 32-bit pixels
    for (int y = 0; y < 4; ++y) for (int x = 0; x < 8; ++x) { const int b = (x & 1) | (y & 1) << 1 | (x >> 1 & 1) << 2 | (y >> 1) << 3 | (x >> 2) << 4; blkX[b] = x; blkY[b] = y; }
    uint8_t lin[256]; for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) for (int k = 0; k < 4; ++k) lin[((y >> 1) * 16 + (y & 1) * 2 + (x & 1) + (x >> 1) * 4) * 4 + k] = (y * 8 + x) * 4 + k;
    static const int a8[4] = {0, 4, 16, 20}, a4[4] = {0, 8, 32, 40};
    for (int y = 0; y < 16; ++y) { const int g = y >> 1 & 1, c = y >> 2, sw = g ^ (c & 1); for (int x = 0; x < 16; ++x) perm8[y * 16 + x] = lin[a8[x & 3] + ((x >> 2 & 1) ^ sw) * 32 + (x >> 3) * 2 + (y & 1) * 8 + g + c * 64]; for (int x = 0; x < 32; ++x) { const int n = a4[x & 3] + ((x >> 2 & 1) ^ sw) * 64 + (x >> 3) * 2 + (y & 1) * 16 + g + c * 128; perm4[y * 32 + x] = lin[n >> 1] << 1 | (n & 1); } }
}
static bool fetchBlock(uint32_t b, uint8_t *o, uint32_t &hint)
{ // one 256-byte block of PS2 memory, from whichever 32-bit picture was sent there last
    if (!g_perm) { g_perm = true; permInit(); }
    auto get = [&](uint32_t bp) { const Rec &r = recs[bp]; if (!r.data || r.psm != 0 || b < bp || !r.bytes) return false; const uint32_t rel = b - bp, pg = rel >> 5, bw = r.bw ? r.bw : 1; const int x = (pg % bw) * 64 + blkX[rel & 31] * 8, y = (pg / bw) * 32 + blkY[rel & 31] * 8; if (x + 8 > r.w || y + 8 > r.h) return false; const uint8_t *px = rdp(PX(r)); if (!px) return false; for (int j = 0; j < 8; ++j) memcpy(o + j * 32, px + ((y + j) * r.w + x) * 4, 32); return true; };
    if (hint < 0x4000 && get(hint)) return true; uint32_t best = 0, at = ~0u; for (uint16_t c : src32) if (c <= b && recs[c].order > best && get(c)) { best = recs[c].order; at = c; } hint = at; return at != ~0u && get(at);
}
static Rec *unshuffle(uint32_t bp, uint32_t psm, uint32_t bw, int tw, int th)
{
    const uint32_t sig = blockSig(bp, psm == 0 ? (th + 31) / 32 * bw * 32 : ((th + (psm == 0x14 ? 127 : 63)) >> (psm == 0x14 ? 7 : 6)) * (bw > 1 ? bw >> 1 : 1) * 32); for (Der &d : ders) if (d.r.data && d.r.blob >= 0 && blobs[d.r.blob].serial == d.r.serial && blobs[d.r.blob].data && d.bp == bp && d.psm == psm && d.bw == bw && d.r.w == std::max(tw, psm == 0x14 ? 32 : 0) && d.r.h == th && d.sig == sig) return &d.r;
    const bool t4 = psm == 0x14, c32 = psm == 0; if (c32 && (tw * th > 512 * 512 || !bw)) return nullptr; if ((!t4 && !c32 && psm != 0x13) || tw < 16 || th < 16 || tw > 1024 || th > 1024) return nullptr; if (t4 && tw < 32) tw = 32; const size_t bytes = c32 ? (size_t)tw * th * 4 : (size_t)tw * th >> t4; tpos = (tpos + 63) & ~63u; if (tpos + bytes > THALF) return nullptr;
    static uint8_t *tmp = (uint8_t *)malloc(1 << 20); uint8_t blk[256]; uint32_t hint = ~0u; const uint32_t ppr = bw > 1 ? bw >> 1 : 1; bool any = false; const int pitch = t4 ? tw / 2 : tw;
    if (c32) for (int y = 0; y < th; y += 8) for (int x = 0; x < tw; x += 8)
    { // a 32-bit picture sent one memory page wide but shown several pages wide
        const int px = x >> 3 & 7, py = y >> 3 & 3; const uint32_t in = (px & 1) | (py & 1) << 1 | (px >> 1 & 1) << 2 | (py >> 1) << 3 | (px >> 2) << 4; const bool ok = fetchBlock(bp + ((y >> 5) * bw + (x >> 6)) * 32 + in, blk, hint); any |= ok; if (!ok) memset(blk, 0, 256); for (int j = 0; j < 8; ++j) memcpy(tmp + ((y + j) * tw + x) * 4, blk + j * 32, 32);
    }
    else for (int y = 0; y < th; y += 16) for (int x = 0; x < tw; x += t4 ? 32 : 16)
    {
        const int px = t4 ? x >> 5 & 3 : x >> 4 & 7, py = t4 ? y >> 4 & 7 : y >> 4 & 3; const uint32_t in = t4 ? (py & 1) | (px & 1) << 1 | (py >> 1 & 1) << 2 | (px >> 1) << 3 | (py >> 2) << 4 : (px & 1) | (py & 1) << 1 | (px >> 1 & 1) << 2 | (py >> 1) << 3 | (px >> 2) << 4;
        const uint32_t page = (y >> (t4 ? 7 : 6)) * ppr + (x >> 7); const bool ok = fetchBlock(bp + page * 32 + in, blk, hint); any |= ok; if (!ok) memset(blk, 0, 256);
        if (t4) for (int j = 0; j < 16; ++j) { uint8_t *o = tmp + (y + j) * pitch + x / 2; const uint16_t *m = perm4 + j * 32; for (int i = 0; i < 16; ++i) { const int a = m[i * 2], b = m[i * 2 + 1]; o[i] = (blk[a >> 1] >> (a & 1) * 4 & 15) | (blk[b >> 1] >> (b & 1) * 4 & 15) << 4; } }
        else for (int j = 0; j < 16; ++j) { uint8_t *o = tmp + (y + j) * pitch + x; const uint8_t *m = perm8 + j * 16; for (int i = 0; i < 16; ++i) o[i] = blk[m[i]]; }
    }
    if (!any) return nullptr; ++st_unsh; Der &d = ders[derNext++ & 127]; d = {bp, psm, bw, sig, {bp, psm, tw, th, tcur + tpos, ++g_serial, gx_flips, (uint32_t)bytes, bw, 0, 0, newBlob(tcur + tpos, bytes, tw, th, psm, gx_flips)}}; if (d.r.blob < 0) { d.r.data = nullptr; return nullptr; } blobs[d.r.blob].serial = d.r.serial; memcpy(d.r.data, tmp, bytes); memcpy(rdp(d.r.data), tmp, bytes); tpos += bytes; return &d.r;
}
void beUploadEnd()
{
    if (pendX || pendY)
    { // part of a larger picture (movies are sent in 16x16 tiles)
        if (pend.psm != 0) { ++st_other; dropBlob(blobs[pend.blob]); return; } if (!canvas.px) { canvas.px = (uint32_t *)gpuAlloc(false, 1024 * 512 * 4, SCE_GXM_MEMORY_ATTRIB_READ); canvas.w = 1024; canvas.h = 512; } Rec &r = recs[pend.bp]; if (r.data != (uint8_t *)canvas.px) { if (r.data && r.blob >= 0) --blobs[r.blob].refs; if (r.data && PX(r) && r.psm == 0 && r.serial + 4000 > g_serial) for (int j = 0; j < std::min(r.h, 512); ++j) memcpy(canvas.px + j * 1024, rdp(PX(r)) + j * r.w * 4, std::min(r.w, 1024) * 4); r = {pend.bp, 0, 1024, 512, (uint8_t *)canvas.px, pend.serial, gx_flips, 0, 16, 0, 0, -1}; }
        for (int j = 0; j < pend.h && pendY + j < 512; ++j) memcpy(canvas.px + (pendY + j) * 1024 + pendX, rdp(pend.data) + j * pend.w * 4, std::min(pend.w, 1024 - pendX) * 4); r.serial = pend.serial; dropBlob(blobs[pend.blob]); return;
    }
    memcpy(pend.data, rdp(pend.data), pend.bytes); setRec(pend); noteUpload(recs[pend.bp & 0x3fff]);
}
static uint64_t st_upKB, st_hash, st_newKB, st_up;
static uint32_t hashBytes(const uint8_t *d, size_t n, size_t start = 0, size_t step = 64)
{
    uint32x4_t a = vdupq_n_u32(0x9e3779b9u), b = vdupq_n_u32(0x85ebca6bu), c = vdupq_n_u32(0xc2b2ae35u), e = vdupq_n_u32(0x27d4eb2fu); const uint32x4_t m = vdupq_n_u32(16777619u); size_t i = start;
    for (; i + 64 <= n; i += step) { __builtin_prefetch(d + i + step * 4); __builtin_prefetch(d + i + step * 4 + 32); // cache lines are 32 bytes
        a = vmulq_u32(veorq_u32(a, vld1q_u32((const uint32_t *)(d + i))), m); b = vmulq_u32(veorq_u32(b, vld1q_u32((const uint32_t *)(d + i + 16))), m); c = vmulq_u32(veorq_u32(c, vld1q_u32((const uint32_t *)(d + i + 32))), m); e = vmulq_u32(veorq_u32(e, vld1q_u32((const uint32_t *)(d + i + 48))), m); a = vextq_u32(a, a, 1); c = vextq_u32(c, c, 1); a = veorq_u32(a, vshrq_n_u32(a, 15)); b = veorq_u32(b, vshrq_n_u32(b, 14)); c = veorq_u32(c, vshrq_n_u32(c, 13)); e = veorq_u32(e, vshrq_n_u32(e, 16)); }
    uint32_t t[16]; vst1q_u32(t, a); vst1q_u32(t + 4, b); vst1q_u32(t + 8, c); vst1q_u32(t + 12, e); uint32_t h = (uint32_t)n; for (uint32_t v : t) h = ((h ^ v) * 16777619u) ^ (h >> 13); for (i = n & ~(size_t)63; i < n; ++i) h = (h ^ d[i]) * 16777619u; return h;
}
void rtSheet(uint32_t a, uint32_t n);
struct NewPic { unsigned flip; int w, h; uint32_t psm, bp, src; }; static NewPic nw[16]; static unsigned nwAt; // the last pictures that were new
static char sw[900]; static unsigned swN;
const uint8_t *gsOrigin(const uint8_t *);
// Four places for every address: with one, two large pictures that fell on the same place threw each other out for every picture drawn (264 KB each time).
static uint16_t &srcSlot(const uint8_t *key) { const uint32_t h = ((uintptr_t)key >> 4) * 2654435761u >> 19 & ~3u; int old = 0; uint32_t age = 0; for (int i = 0; i < 4; ++i) { const uint16_t v = bySrc[h + i]; if (!v || !blobs[v].data || !blobs[v].src) { if (age != ~0u) { old = i; age = ~0u; } continue; } if (blobs[v].src == key) return bySrc[h + i]; const uint32_t a = gx_flips - blobs[v].used; if (a > age) { age = a; old = i; } } return bySrc[h + old]; }
// Only these are checked a quarter at a time where the drawing runs beside the game. Letter sheets (8 KB) and colour tables are small and change in one corner: always whole.
static bool bigPic(uint32_t psm, int h, size_t bytes) { return bytes > 8192 && !(psm == 0 && h <= 32); }
uint32_t gx_list; unsigned gx_wouldMiss, gx_sheets, gx_wrongSheet; // which list is being drawn: within one list a picture at the same address is the same picture
void beUploadWhole(uint32_t bp, uint32_t bw, uint32_t psm, int x, int y, int w, int h, const uint8_t *d, size_t bytes)
{ // the game sends most pictures again every frame: recognise those by their contents and keep the copy we have
    if (w == 16 && h == 16 && psm == 0 && vid_frame.load()) { bool first = false; if (uint8_t *v = vidFind(d, first)) { for (int k = 0; k < 4 && bw == 1; ++k) owner[(bp + k) & 0x3fff] = 0x55000000u + g_serial; if (first) { Rec &r = recs[bp & 0x3fff]; if (r.data && r.blob >= 0) --blobs[r.blob].refs; r = {bp, 0, vid_w, vid_h, v, ++g_serial, gx_flips, 0, (uint32_t)vid_w >> 6, 0, 0, -1}; } return; } } // movie tiles: the whole picture is already in video memory
    if (x || y) { if (uint8_t *o = beUploadBegin(bp, bw, psm, x, y, w, h, bytes)) { memcpy(o, d, bytes); beUploadEnd(); } return; }
    const uint8_t *const key = gsOrigin(d); // where the game has it: small ones come from a copy
    static const uint8_t *gx_sw; if (psm == 0x13 && w == 256 && h == 256 && bw == 4) gx_sw = key + 65536 + 1280 - 0x0; if (bytes == 1024 && gx_sw == key && key != d) { unsigned now = 0, old = 0; for (int i = 3; i < 1024; i += 4) now += d[i], old += key[i]; if (swN + 24 < sizeof sw) swN += snprintf(sw + swN, 24, now == old ? " %u" : " %u(%u)", now / 128, old / 128); } // the swirl: step drawn, and the one the game already had in memory by now
    if (bytes > 1024 && bytes <= 8192) { const size_t o = key - g_ram; /* not the colour tables: they are copied, and there are so many that they would push the sheets off the list */ if (o < 0x2000000) rtSheet(o, bytes); }
    st_upKB += bytes; const uint64_t t0 = tick(); const bool big = bigPic(psm, h, bytes); /* small 32-bit ones hold colour tables in one corner: always check them whole */ const int q = big ? gx_flips & 3 : 0; uint16_t &slot = srcSlot(key); int hit = 0; if (slot) { const Blob &b = blobs[slot]; if (b.data && b.src == key && b.chk == gx_list && b.bytes == bytes && b.w == w && b.h == h && b.psm == psm) hit = slot; } const uint32_t hq = hit ? 0 : hashBytes(d, bytes, q * 64, big ? 256 : 64);
    // Large pictures: check a quarter of the lines each frame, a different quarter every time, so any change is noticed within four frames (usually at once).
    st_hash += tick() - t0; if (!hit) { Blob &b = blobs[slot]; if (slot && b.data && b.src == key && b.bytes == bytes && b.w == w && b.h == h && b.psm == psm && b.part[q] == hq) hit = slot; }
    if (!hit) { Rec &r = recs[bp & 0x3fff]; if (r.data && r.blob > 0) { Blob &b = blobs[r.blob]; if (b.data && b.src && b.bytes == bytes && b.w == w && b.h == h && b.psm == psm)
    { // another picture that was in the same place before: it has to be the same in every part, or a letter sheet whose checked quarter is empty in both shows the wrong text
        bool same = b.part[q] == hq; if (same && big) for (int k = 0; k < 4 && same; ++k) same = k == q || hashBytes(d, bytes, k * 64, 256) == b.part[k]; if (same) hit = r.blob;
        if (!same && bytes == 8192 && psm != 0 && b.src != key) { const int qq = gx_flips & 3; if (hashBytes(rdp(b.data), bytes, qq * 64, 256) == hashBytes(d, bytes, qq * 64, 256)) ++gx_wrongSheet; }
    } } }
    if (hit) { ++st_same; Blob &b = blobs[hit]; b.used = gx_flips; if (b.src == key) b.chk = gx_list; Rec n = {bp, psm, w, h, b.data, b.serial, gx_flips, (uint32_t)bytes, bw, b.hash, 0, hit}; setRec(n); noteUpload(recs[bp & 0x3fff]); return; }
    if (bytes == 64 * 800 * 4 && w == 64) { static int c; if (c++ < 400) { unsigned ff = 0, n = 0; for (size_t i = 0; i < bytes; i += 509, ++n) ff += d[i] == 255; hostLog("new large menu picture from %x: white %u%%, picture %u", (unsigned)(key - g_ram), ff * 100 / n, gx_flips); } } // for the belt editor
    if (bytes == 8192 && psm != 0 && slot && blobs[slot].data && blobs[slot].src == key && blobs[slot].bytes == bytes) { ++gx_sheets; const int qq = gx_flips & 3; gx_wouldMiss += hashBytes(rdp(blobs[slot].data), bytes, qq * 64, 256) == hashBytes(d, bytes, qq * 64, 256); } // how often the old quarter check would have overlooked new letters
    nw[nwAt++ & 15] = {gx_flips, w, h, psm, bp, (uint32_t)(key - g_ram)};
    st_newKB += bytes; if (uint8_t *o = beUploadBegin(bp, bw, psm, 0, 0, w, h, bytes)) { memcpy(o, d, bytes); Blob &b = blobs[pend.blob]; for (int k = 0; k < (big ? 4 : 1); ++k) b.part[k] = hashBytes(o, bytes, k * 64, big ? 256 : 64); /* of our copy, not of the game's data: that can change while it is being copied, and a torn copy must not count as up to date */ b.src = key; b.chk = gx_list; b.hash = pend.hash = b.part[0] ^ b.part[1] * 3 ^ b.part[2] * 5 ^ b.part[3] * 7; if (slot && blobs[slot].src == key) { Blob &o2 = blobs[slot]; o2.src = nullptr; if (o2.refs <= 0) dropBlob(o2); } slot = pend.blob; beUploadEnd(); }
    st_up += tick() - t0;
}
void beCopy(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, int, int, int, int, int, int) { ++st_other; }
struct PalKey { uint32_t serial, cfg, texa; uint32_t *out; }; static PalKey pk[1024]; static unsigned st_pal; // finished colour tables; they stay valid until their half of the buffer is given up
static PalKey &palSlot(uint32_t serial, uint32_t cfg, uint32_t texa) { uint32_t h = (serial ^ cfg * 0x9e3779b1u ^ texa * 0x85ebca6bu) * 2654435761u; return pk[h >> 22]; }
static inline uint32_t c16(uint32_t v, uint32_t ta) { const uint32_t rgb = (v & 0x1f) << 3 | (v & 0x3e0) << 6 | (v & 0x7c00) << 9; const uint32_t a = v & 0x8000 ? ta >> 8 & 255 : ((ta >> 16 & 1) && !(v & 0x7fff)) ? 0 : ta & 255; return rgb | a << 24; }
static bool fetchBlock(uint32_t b, uint8_t *o, uint32_t &hint);
static uint32_t *palette(uint64_t tex0, uint32_t texa)
{
    const uint32_t cbp = (tex0 >> 37) & 0x3fff, cpsm = (tex0 >> 51) & 15, csa = (tex0 >> 56) & 31; const bool t8 = ((tex0 >> 20) & 63) == 0x13 || ((tex0 >> 20) & 63) == 0x1b; Rec *rp = &recs[cbp]; Rec in; static uint32_t inPx[256]; if (rp->data) rp->used = gx_flips;
    if (!rp->data || rp->w > 64 || (rp->psm == 0) != (cpsm == 0) || (cpsm == 0 && !fresh(*rp)))
    { // colour table sent as part of a larger picture: collect its four 8x8 blocks
        if (cpsm != 0) return nullptr; uint8_t b[256]; uint32_t hint = ~0u; const uint32_t key = 0x80000000u | (blockSig(cbp, 4) ^ cbp); const uint32_t cf = cpsm | csa << 4 | (uint32_t)t8 << 9; { const PalKey &h = palSlot(key, cf, texa); if (h.out && h.serial == key && h.cfg == cf && h.texa == texa) return h.out; }
        for (int k = 0; k < 4; ++k) { if (!fetchBlock(cbp + k, b, hint)) { if (!k) return nullptr; memset(b, 0, 256); } for (int j = 0; j < 8; ++j) memcpy(inPx + ((k >> 1) * 8 + j) * 16 + (k & 1) * 8, b + j * 32, 32); } in = {cbp, 0, 16, 16, (uint8_t *)inPx, key, gx_flips, 0, 1, 0, 0, -1}; rp = &in;
    }
    const Rec &r = *rp; const uint8_t *rpx = rdp(PX(r)); if (!rpx) return nullptr; const uint32_t cfg = cpsm | csa << 4 | (uint32_t)t8 << 9;
    PalKey &slot = palSlot(r.serial, cfg, texa); if (slot.out && slot.serial == r.serial && slot.cfg == cfg && slot.texa == texa) return slot.out; ++st_pal;
    tpos = (tpos + 63) & ~63u; const int n = t8 ? 256 : 16; if (tpos + n * 4 > THALF) { ++st_full; return nullptr; } uint32_t *o = (uint32_t *)(tcur + tpos); tpos += n * 4; const int base = t8 ? 0 : csa * 16;
    for (int i = 0; i < n; ++i) { const int e = base + i; int p = r.w >= 16 ? ((e >> 5 << 1 | (e >> 3 & 1)) * r.w + ((e & 7) | (e >> 1 & 8))) : e; if (r.w >= 16 && r.h <= 2 && n == 16) p = (e >> 3) * r.w + (e & 7); if (p >= r.w * r.h) p = 0; pal[i] = cpsm == 0 ? ((const uint32_t *)rpx)[p] : c16(((const uint16_t *)rpx)[p], texa); } memcpy(o, pal, n * 4);
    slot = {r.serial, cfg, texa, o}; return o;
}
// ---- drawing ----
static float SX = 725.333f / 640, SY = 544.0f / 224, OX = 117.333f; static unsigned st_draws, st_verts; static uint64_t st_wait, st_end, st_dr;
static void beginScene()
{
    if (inScene) return; const uint64_t t = tick(); sceGxmNotificationWait(&note[back]); st_wait += tick() - t; vpos = 0; inScene = true;
    check(sceGxmBeginScene(ctx, 0, rtgt, nullptr, nullptr, sync[back], &color[back], &depth), "begin"); sceGxmSetViewport(ctx, W / 2, W / 2, H / 2, -H / 2, 0.0f, 1.0f); sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE); sceGxmSetVertexProgram(ctx, vprog); sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0, 0);
}
static int clip(V *p, int n, float lim, int ax, bool less) // Sutherland-Hodgman against one scissor edge
{
    V o[12]; int m = 0; for (int i = 0; i < n; ++i) { const V &a = p[i], &b = p[(i + 1) % n]; const float da = less ? lim - (&a.x)[ax] : (&a.x)[ax] - lim, db = less ? lim - (&b.x)[ax] : (&b.x)[ax] - lim; if (da >= 0) o[m++] = a; if ((da >= 0) != (db >= 0) && m < 11) { const float k = da / (da - db); V c; for (int j = 0; j < 6; ++j) (&c.x)[j] = (&a.x)[j] + ((&b.x)[j] - (&a.x)[j]) * k; c.rgba = 0; for (int s = 0; s < 32; s += 8) { const float u = a.rgba >> s & 255, w = b.rgba >> s & 255; c.rgba |= (uint32_t)(u + (w - u) * k) << s; } o[m++] = c; } } memcpy(p, o, m * sizeof(V)); return m;
}
static void drawSame(const GsState &s, const GsVtx *v, uint32_t n);
// Text pictures are 512 wide but arrive as separate 128-wide memory pages. Sort the triangles by page, one colour run at a time so shadows stay below letters.
static bool splitPages(const GsState &s, const GsVtx *v, uint32_t n)
{
    const uint32_t bp = s.tex0 & 0x3fff, psm = (s.tex0 >> 20) & 63, tbw = s.tex0 >> 14 & 63; if (psm != 0x13 && psm != 0x14) return false; const Rec &r = recs[bp]; if (!r.data || r.psm != psm || r.bw >= tbw || tbw < 4) return false;
    const float pw = 128, ph = psm == 0x14 ? 128 : 64, tw = s.flags & 8 ? 1 : 1 << ((s.tex0 >> 26) & 15), th = s.flags & 8 ? 1 : 1 << ((s.tex0 >> 30) & 15); static std::vector<uint8_t> pg; pg.resize(n / 3); uint32_t used = 0; const int ppr = tbw >> 1;
    for (uint32_t i = 0; i + 2 < n; i += 3) { float u = 1e9f, w = 1e9f; for (int k = 0; k < 3; ++k) { const GsVtx &a = v[i + k]; const float q = a.q != 0 ? 1 / a.q : 1; u = std::min(u, a.s * q * tw); w = std::min(w, a.t * q * th); } const int x = std::max(0, std::min(ppr - 1, (int)((u + 0.6f) / pw))), y = std::max(0, std::min(7, (int)((w + 0.6f) / ph))); const int id = std::min(31, y * ppr + x); pg[i / 3] = id; used |= 1u << id; }
    if (!(used & ~1u)) return false; static std::vector<GsVtx> t;
    for (uint32_t i = 0; i < n;)
    {
        uint32_t e = i + 3; const uint32_t c = v[i].rgba; while (e < n && v[e].rgba == c) e += 3; uint32_t left = 0; for (uint32_t j = i; j < e; j += 3) left |= 1u << pg[j / 3];
        while (left) { const int id = __builtin_ctz(left); left &= left - 1; t.clear(); const float du = (id % ppr) * pw / tw, dv = (id / ppr) * ph / th; for (uint32_t j = i; j < e; j += 3) if (pg[j / 3] == id) for (int k = 0; k < 3; ++k) { GsVtx a = v[j + k]; a.s -= du * a.q; a.t -= dv * a.q; t.push_back(a); } GsState q = s; q.tex0 = (s.tex0 & ~0xfffffull) | ((bp + id * 32) & 0x3fff) | 2u << 14; drawSame(q, t.data(), t.size()); }
        i = e;
    }
    return true;
}
void beDraw(const GsState &s, const GsVtx *v, uint32_t n) { const uint64_t t = tick(); if (!(s.flags & 1) || !splitPages(s, v, n)) drawSame(s, v, n); st_dr += tick() - t; }
static void drawSame(const GsState &s, const GsVtx *v, uint32_t n)
{
    beginScene(); if (vpos + n * 3 + 64 > VBYTES / sizeof(V)) { ++st_full; return; } const bool tme = s.flags & 1; SceGxmTexture tx; float us = 1, vs = 1;
    if (tme)
    {
        const uint32_t bp = s.tex0 & 0x3fff, psm = (s.tex0 >> 20) & 63; uint32_t *p = nullptr; if (psm == 0x13 || psm == 0x14 || psm == 0x1b || psm == 0x24 || psm == 0x2c) { p = palette(s.tex0, s.texa); if (!p) { ++st_miss; static std::map<uint32_t, int> seen; const uint32_t cb = s.tex0 >> 37 & 0x3fff; if (seen.size() < 40 && !seen[cb]++) hostLog("no palette at %x for picture %x type %x", cb, bp, psm); return; } }
        Rec *rp = &recs[bp]; const bool usable = rp->data && rp->psm == psm, bent = usable && psm == 0 && rp->bytes && rp->bw != (s.tex0 >> 14 & 63) && rp->h > 32; if (!usable || bent || !fresh(*rp)) { Rec *un = unshuffle(bp, psm, s.tex0 >> 14 & 63, 1 << ((s.tex0 >> 26) & 15), 1 << ((s.tex0 >> 30) & 15)); rp = un ? un : usable ? rp : nullptr; } if (!rp) { const Rec &r = recs[bp]; ++st_miss; static std::map<uint32_t, int> seen; if (seen.size() < 60 && !seen[bp << 8 | psm]++) hostLog("no picture at %x type %x (have type %x %dx%d) frame buffer %x", bp, psm, r.data ? r.psm : 0xff, r.w, r.h, (unsigned)(s.frame & 0x1ff)); return; } Rec &r = *rp; r.used = gx_flips; const uint8_t *rpx = PX(r); if (r.blob >= 0) blobs[r.blob].used = gx_flips; if (!rpx) { ++st_miss; return; } const int tw = 1 << ((s.tex0 >> 26) & 15), th = 1 << ((s.tex0 >> 30) & 15); int rc = -1;
        if (psm == 0x13 || psm == 0x14) { rc = sceGxmTextureInitLinear(&tx, rpx, psm == 0x13 ? SCE_GXM_TEXTURE_FORMAT_P8_ABGR : SCE_GXM_TEXTURE_FORMAT_P4_ABGR, r.w, r.h, 0); sceGxmTextureSetPalette(&tx, p); }
        else if (psm == 0 || psm == 1) rc = sceGxmTextureInitLinear(&tx, rpx, SCE_GXM_TEXTURE_FORMAT_A8B8G8R8, r.w, r.h, 0); if (rc < 0) { static int c; if (c++ < 10) hostLog("texture psm %x %dx%d: %08x", psm, r.w, r.h, rc); ++st_miss; return; }
        const SceGxmTextureFilter mag = (s.tex1 >> 5) & 1 ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT; sceGxmTextureSetMagFilter(&tx, mag); sceGxmTextureSetMinFilter(&tx, mag); const int wu = s.clamp & 3, wv = (s.clamp >> 2) & 3; sceGxmTextureSetUAddrMode(&tx, wu == 0 && !(r.w & (r.w - 1)) ? SCE_GXM_TEXTURE_ADDR_REPEAT : SCE_GXM_TEXTURE_ADDR_CLAMP); sceGxmTextureSetVAddrMode(&tx, wv == 0 && !(r.h & (r.h - 1)) ? SCE_GXM_TEXTURE_ADDR_REPEAT : SCE_GXM_TEXTURE_ADDR_CLAMP); if (wu > 2 || wv > 2) ++st_region;
        sceGxmSetFragmentTexture(ctx, 0, &tx); if (s.flags & 8) { us = 1.0f / r.w; vs = 1.0f / r.h; } else { us = (float)tw / r.w; vs = (float)th / r.h; }
    }
    const float x0 = s.scissor & 0x7ff, x1 = (s.scissor >> 16 & 0x7ff) + 1, y0 = s.scissor >> 32 & 0x7ff, y1 = (s.scissor >> 48 & 0x7ff) + 1; const bool full = x0 <= 0 && x1 >= 640 && y0 <= 0 && y1 >= 224; V *o = vbuf[back] + vpos, *b = o; const size_t room = VBYTES / sizeof(V) - vpos;
    if (full) { for (uint32_t i = 0; i < n; ++i) { const uint32x4_t a = vld1q_u32((const uint32_t *)(v + i)), c = vld1q_u32((const uint32_t *)(v + i) + 4); vst1q_u32((uint32_t *)(o + i), a); vst1q_u32((uint32_t *)(o + i) + 4, c); } o += n; } // same layout; copied whole because the target memory is uncached
    else for (uint32_t i = 0; i + 2 < n && (size_t)(o - b) + 30 < room; i += 3)
    {
        V p[12]; for (int k = 0; k < 3; ++k) memcpy(&p[k], &v[i + k], 32); bool in = true; for (int k = 0; k < 3; ++k) in &= p[k].x >= x0 && p[k].x <= x1 && p[k].y >= y0 && p[k].y <= y1; int m = 3; if (!in) { m = clip(p, m, x0, 0, false); if (m) m = clip(p, m, x1, 0, true); if (m) m = clip(p, m, y0, 1, false); if (m) m = clip(p, m, y1, 1, true); } for (int k = 2; k < m; ++k) { *o++ = p[0]; *o++ = p[k - 1]; *o++ = p[k]; }
    }
    const uint32_t cnt = o - b; if (!cnt) return; const int atst = s.test & 1 ? (s.test >> 1 & 7) : 1, blend = !(s.flags & 4) ? 0 : (s.alpha >> 2 & 3) == 2 ? 2 : 1; const bool test = tme && atst == 5; SceGxmFragmentProgram *fp = fprog[tme][test][blend]; sceGxmSetFragmentProgram(ctx, fp);
    const int zt = s.test & 0x10000 ? s.test >> 17 & 3 : 1; sceGxmSetFrontDepthFunc(ctx, zt == 2 ? SCE_GXM_DEPTH_FUNC_GREATER_EQUAL : zt == 3 ? SCE_GXM_DEPTH_FUNC_GREATER : zt == 0 ? SCE_GXM_DEPTH_FUNC_NEVER : SCE_GXM_DEPTH_FUNC_ALWAYS); sceGxmSetFrontDepthWriteEnable(ctx, s.zbuf >> 32 & 1 ? SCE_GXM_DEPTH_WRITE_DISABLED : SCE_GXM_DEPTH_WRITE_ENABLED);
    void *ub; sceGxmReserveVertexDefaultUniformBuffer(ctx, &ub); const float xf[4] = {SX * 2 / W, -SY * 2 / H, OX * 2 / W - 1, 1}, uv[4] = {us, vs, 0, 0}; sceGxmSetUniformDataF(ub, uXf, 0, 4, xf); sceGxmSetUniformDataF(ub, uUv, 0, 4, uv); if (test) { void *fb; sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fb); const float ref = ((s.test >> 4 & 255) - 0.5f) / 255; sceGxmSetUniformDataF(fb, uRef, 0, 1, &ref); }
    for (uint32_t k = 0; k < cnt; k += 65535) { sceGxmSetVertexStream(ctx, 0, b + k); sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, std::min(cnt - k, 65535u)); } vpos += cnt; ++st_draws; st_verts += cnt;
}
void beLines(const GsState &s, const GsVtx *v, uint32_t n) { GsVtx q[6]; for (uint32_t i = 0; i + 1 < n; i += 2) { const float dx = v[i + 1].x - v[i].x, dy = v[i + 1].y - v[i].y; const bool wide = dx * dx > dy * dy; q[0] = v[i]; q[1] = v[i]; q[2] = v[i + 1]; q[3] = v[i + 1]; (wide ? q[1].y : q[1].x) += 1; (wide ? q[3].y : q[3].x) += 1; GsVtx t[6] = {q[0], q[1], q[2], q[2], q[1], q[3]}; beDraw(s, t, 6); } }
static volatile int gx_step; static uint32_t vcount[FRAMES], dcount[FRAMES]; static uint64_t sentAt[FRAMES];
// Called by the watcher while the picture stands still: where is the drawing thread, and which pictures has the graphics chip not finished?
void gxStuck(unsigned n)
{
    char b[500]; int l = 0; const uint64_t now = hostUs();
    for (int i = 0; i < FRAMES; ++i)
    {
        const int open = (int)(note[i].value - *note[i].address); l += snprintf(b + l, sizeof b - l, " [%d%s%s] %s, sent %u ms ago, %u vertices", i, i == back ? " next" : "", i == front ? " last" : "", open > 0 ? "NOT finished" : "done", (unsigned)((now - sentAt[i]) / 1000), vcount[i]);
        if (open > 0)
        { // anything odd in what it was given?
            unsigned bad = 0; float mx = 0, mt = 0; double area = 0; const V *v = vbuf[i]; for (uint32_t k = 0; k + 2 < vcount[i]; k += 3) { for (int j = 0; j < 3; ++j) { const V &a = v[k + j]; if (!std::isfinite(a.x + a.y + a.z + a.s + a.t + a.q)) ++bad; else { mx = std::max(mx, std::max(std::fabs(a.x), std::fabs(a.y))); mt = std::max(mt, std::max(std::fabs(a.s), std::fabs(a.t))); } } area += std::fabs((v[k + 1].x - v[k].x) * (v[k + 2].y - v[k].y) - (v[k + 2].x - v[k].x) * (v[k + 1].y - v[k].y)) / 2; }
            l += snprintf(b + l, sizeof b - l, " (odd numbers %u, largest place %.0f, texture %.0f, %.1f screens of area)", bad, mx, mt, area / (640 * 224));
        }
        l += snprintf(b + l, sizeof b - l, ";");
    }
    hostLog("stuck for %u refreshes at step %d of handing over (1 bars 2 end 3 queue 4 chip), queued %u shown %u:%s", n, gx_step, g_queued.load(), g_shown.load(), b);
}
static void bars() { GsState s; memset(&s, 0, sizeof s); s.test = 0x30000; s.scissor = (uint64_t)2047 << 16 | (uint64_t)2047 << 48; s.zbuf = 1ull << 32; GsVtx t[12]; int n = 0; const float w = OX / SX + 1; for (float a : {-w, 639.0f}) { const float x[2] = {a, a + w}; const int c[6][2] = {{0, 0}, {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}}; for (auto &k : c) { GsVtx v; memset(&v, 0, sizeof v); v.x = x[k[0]]; v.y = k[1] * 224.0f; v.z = 1; v.q = 1; v.rgba = 0xff000000u; t[n++] = v; } } beDraw(s, t, 12); }
static unsigned st_swaps, st_slowKB;
static size_t moveBlob(Blob &b, size_t left)
{
    if (!b.data || (b.data >= tcur && b.data < tcur + THALF)) return 0; if (b.refs <= 0 && gx_flips - b.used > (liveBytes > (12u << 20) ? 20u : 240u)) { dropBlob(b); return 0; } if (b.bytes > left && left < (128u << 10)) return (size_t)-1; // next frame
    tpos = (tpos + 63) & ~63u; if (tpos + b.bytes > THALF) { dropBlob(b); ++st_full; return 0; } { const uint8_t *from = rdp(b.data); memcpy(tcur + tpos, from, b.bytes); memcpy(rdp(tcur + tpos), from, b.bytes); st_slowKB += b.bytes; } b.data = tcur + tpos; tpos += b.bytes; return std::min((size_t)b.bytes, left);
}
static unsigned st_torn;
static void tornCheck()
{ // one picture per frame: the game's data has the signature we remember, but our copy is different
    static int at; for (int k = 0; k < 64; ++k) { at = (at + 1) & 4095; const Blob &b = blobs[at]; if (!b.data || !b.src || b.refs <= 0 || gx_flips - b.used > 2) continue; const bool big = bigPic(b.psm, b.h, b.bytes); for (int q = 0; q < (big ? 4 : 1); ++q) if (hashBytes(b.src, b.bytes, q * 64, big ? 256 : 64) != b.part[q]) return; const uint8_t *c = rdp(b.data); if (!memcmp(c, b.src, b.bytes)) return; uint32_t bad = 0, first = b.bytes; for (uint32_t i = 0; i < b.bytes; i += 16) if (memcmp(c + i, b.src + i, 16)) { bad += 16; if (first == b.bytes) first = i; } ++st_torn; static int n; if (n++ < 60) hostLog("torn picture: %dx%d type %x, %u of %u bytes wrong from byte %u, from %x", b.w, b.h, b.psm, bad, b.bytes, first, (unsigned)(b.src - g_ram)); return; }
}
struct Phase { uint32_t wait, end, hash, up, dr, kb, verts, draws, unsh, sum; }; static Phase ph0, phWorst; static unsigned phSlow;
static void phase()
{ // what the slowest picture of the last seconds spent its time on
    Phase n = {(uint32_t)st_wait, (uint32_t)st_end, (uint32_t)st_hash, (uint32_t)st_up, (uint32_t)st_dr, (uint32_t)(st_newKB >> 10), st_verts, st_draws, st_unsh, 0}, d; const uint32_t *a = &n.wait, *b = &ph0.wait; uint32_t *o = &d.wait; for (int i = 0; i < 9; ++i) o[i] = a[i] >= b[i] ? a[i] - b[i] : a[i];
    d.sum = d.end + d.up + d.dr; ph0 = n; if (d.sum > phWorst.sum) phWorst = d; if (d.sum > 11000) ++phSlow;
}
char gx_late[700]; static unsigned lateN, latePrev; // pictures that came more than one refresh after the one before: when, and by how many
// Flash watch (only with the file ux0:data/wpr/camera): looks at every 16th line of every menu picture for a stretch that is suddenly plain white,
// keeps that picture and the next two (a third of the size each way) and writes them to film.bin.
#include <vector>
unsigned rt_mode();
static void camera()
{
    static int on = -1; if (on < 0) { char p[200]; snprintf(p, sizeof p, "%s/camera", hostDir()); FILE *f = fopen(p, "r"); on = f != nullptr; if (f) fclose(f); if (on) hostLog("flash watch on"); } if (!on || rt_mode() != 0) return;
    static std::vector<uint16_t> film; static unsigned left, last, events, looked; static uint64_t spent; static uint8_t was[68][60]; static bool saved = true, first = true; const size_t one = 320 * 181 + 4; static uint32_t line[960]; const uint64_t t0 = hostUs();
    sceGxmNotificationWait(&note[front]); const uint32_t *c = (const uint32_t *)cbuf[front]; unsigned hot = 0, hx = 0, hy = 0; static uint8_t now[68][60];
    for (int y = 1; y < 68; y += 2) { memcpy(line, c + y * 8 * STRIDE, 960 * 4); for (int x = 8; x < 52; ++x) { uint32_t m = 0xffffff; for (int k = 0; k < 16; k += 2) m &= line[x * 16 + k]; now[y][x] = (m & 0xf8f8f8) == 0xf8f8f8; } for (int x = 8; x < 50; ++x) if (now[y][x] && now[y][x + 1] && now[y][x + 2] && !was[y][x] && !was[y][x + 1] && !was[y][x + 2]) { ++hot; hx = x * 16; hy = y * 8; } }
    memcpy(was, now, sizeof was); if (first) { first = false; hot = 0; } ++looked; if (hot >= 1 && hot < 300 && !left) { ++events; left = 3; last = gx_flips; if (film.size() >= one * 108) film.erase(film.begin(), film.begin() + one * 3); char b[500]; int l = 0; b[0] = 0; for (unsigned k = nwAt > 12 ? nwAt - 12 : 0; k != nwAt; ++k) { const NewPic &p = nw[k & 15]; if (gx_flips - p.flip < 6 && l < 420) l += snprintf(b + l, sizeof b - l, " %dx%d type %x at %x from %x (%u ago)", p.w, p.h, p.psm, p.bp, p.src, gx_flips - p.flip); } hostLog("white box no. %u at %u,%u in picture %u (%u places); new pictures:%s", events, hx, hy, gx_flips, hot, b); }
    if (left) { --left; saved = false; film.push_back(gx_flips & 0xffff); film.push_back(events); film.push_back(hx); film.push_back(hy); for (int y = 0; y < 181; ++y) { memcpy(line, c + y * 3 * STRIDE, 960 * 4); for (int x = 0; x < 320; ++x) { const uint32_t v = line[x * 3 + 1]; film.push_back((v & 0xf8) << 8 | (v >> 5 & 0x7e0) | (v >> 19 & 31)); } } }
    spent += hostUs() - t0; if (looked % 3600 == 0) { hostLog("flash watch: %u pictures looked at, %u us each, %u white boxes", looked, (unsigned)(spent / 3600), events); spent = 0; }
    if (!saved && !left && gx_flips - last > 300) { saved = true; static std::vector<uint16_t> out; out = film; hostThread("wpr_film", -4, 1, 32 * 1024, [] { char p[200]; snprintf(p, sizeof p, "%s/film.bin", hostDir()); if (FILE *f = fopen(p, "wb")) { fwrite(out.data(), 2, out.size(), f); fclose(f); } hostLog("film saved: %u pictures", (unsigned)(out.size() / (320 * 181 + 4))); }); }
}
void beFlip(uint64_t, uint64_t)
{
    camera();
    { const unsigned v = g_vsyncs, d = v - latePrev; if (latePrev && d > 1 && lateN + 24 < sizeof gx_late) lateN += snprintf(gx_late + lateN, 24, " %u+%u", latePrev, d - 1); latePrev = v; }
    phase(); tornCheck();
    ++gx_flips; if (!inScene) return; const uint64_t t = hostUs(); gx_step = 1; bars(); const uint64_t tb = hostUs(); gx_step = 2; vcount[back] = vpos; dcount[back] = st_draws; sentAt[back] = tb; ++note[back].value; check(sceGxmEndScene(ctx, nullptr, &note[back]), "end"); inScene = false; const uint64_t t1 = hostUs(); gx_step = 3; sceGxmPadHeartbeat(&color[back], sync[back]); Swap s = {cbuf[back]}; ++g_queued; check(sceGxmDisplayQueueAddEntry(sync[front], sync[back], &s), "queue"); const uint64_t t2 = hostUs(); gx_step = 4; front = back; back = (back + 1) % FRAMES; 
    { // wait for the picture before, and say what is stuck if that takes long
        const volatile unsigned *na = note[back].address; const unsigned nv = note[back].value; const int shown0 = g_shown.load(); bool told = false; for (int w = 0; (int)(*na - nv) < 0 && w < 120; ++w) { sceKernelDelayThread(500); } if ((int)(*na - nv) < 0) { told = true; unsigned v[FRAMES]; for (int i = 0; i < FRAMES; ++i) v[i] = *note[i].address - note[i].value; hostLog("[GPU-bound] the graphics chip has not finished a picture after 60 ms: open %d %d %d, queued %d shown %d (%d at the start)", (int)v[0], (int)v[1], (int)v[2 % FRAMES], g_queued.load(), g_shown.load(), shown0); }
        sceGxmNotificationWait(&note[back]); const uint64_t t3 = hostUs(); if (t3 - t > 60000) hostLog("handing over the picture took %u ms: bars %u, end %u, queue %u, graphics chip %u; draws so far %u, vertices %u, memory used %u of %u KB", (unsigned)(t3 - t) / 1000, (unsigned)(tb - t) / 1000, (unsigned)(t1 - tb) / 1000, (unsigned)(t2 - t1) / 1000, (unsigned)(t3 - t2) / 1000, st_draws, st_verts, (unsigned)(tpos >> 10), (unsigned)(THALF >> 10)); (void)told;
    } gx_step = 0; // the GPU has finished with this frame's buffers
    // Pictures live until the game replaces them. New ones go into one half of the buffer; survivors move over a little each frame, all of them before a half is reused.
    static int scan; if (tpos + (8u << 20) > THALF) { for (Blob &b : blobs) moveBlob(b, (size_t)-1); tside ^= 1; tcur = thalf[tside]; tpos = 0; scan = 0; ++st_swaps; memset(pk, 0, sizeof pk); }
    else { size_t left = 128 << 10; while (scan < 4096 && left) { const size_t n = moveBlob(blobs[scan], left); if (n == (size_t)-1) break; left -= n; ++scan; } } st_end += hostUs() - t;
}
extern unsigned gs_huge;
void gxLate() { extern std::atomic<unsigned> vid_reused; if (unsigned n = vid_reused.exchange(0)) hostLog("%u pictures lay where a movie used to be", n);  if (swN) { swN = 0; hostLog("swirl steps:%s", sw); }  if (!lateN) return; lateN = 0; hostLog("late pictures (refresh + how many missed):%s", gx_late); }
void gxReport(char *o, size_t n) { snprintf(o, n, "draws %u vertices %u missing textures %u reordered %u same %u region %u overflow %u swaps %u other %u gpu wait %u us end %u us; uploads %u KB checked in %u us, new %u KB took %u us, drawing %u us, kept %u KB; slowest picture %u us (end %u check %u new %u draw %u us, %u KB %u vertices %u draws %u reordered), %u slow; owners %u us, %u colour tables, %u KB moved, %u passed over, %u wrapped pieces left out so far", st_draws, st_verts, st_miss, st_unsh, st_same, st_region, st_full, st_swaps, st_other, (unsigned)st_wait, (unsigned)st_end, (unsigned)(st_upKB >> 10), (unsigned)st_hash, (unsigned)(st_newKB >> 10), (unsigned)st_up, (unsigned)st_dr, liveBytes >> 10, phWorst.sum, phWorst.end, phWorst.hash, phWorst.up, phWorst.dr, phWorst.kb, phWorst.verts, phWorst.draws, phWorst.unsh, phSlow, (unsigned)st_own, st_pal, st_slowKB >> 10, g_skipped.exchange(0), gs_huge); st_slowKB = 0; st_own = 0; st_pal = 0; phWorst = {}; phSlow = 0; ph0 = {}; st_upKB = st_hash = st_newKB = st_up = st_dr = 0; st_draws = st_verts = st_miss = st_same = st_unsh = st_region = st_full = st_swaps = st_other = 0; st_wait = st_end = 0; }
