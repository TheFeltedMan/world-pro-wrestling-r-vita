#include "rt.h"
#include <atomic>
unsigned rtMode(); std::atomic<uint64_t> g_lastKey{0};
extern unsigned rt_preempts, rt_pokes; void rtDump(); void rtStall(unsigned); void rtWho();
#include "spu.h"
#include "video.h"
#include <cstdio>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
unsigned int _newlib_heap_size_user = 80 * 1024 * 1024; unsigned int sceUserMainThreadStackSize = 256 * 1024;
bool gxInit(); void gxReport(char *, size_t); void gxLate(); extern unsigned gx_mainMem, gx_vramMem, gx_flips; extern std::atomic<uint64_t> rt_idleUs, rt_gsBusy, rt_gsWait;
uint32_t rtPad(uint8_t *lx, uint8_t *ly, uint8_t *rx, uint8_t *ry)
{ // face buttons, d-pad, Start and Select use the same bits on both machines; L and R act as L1 and R1
    SceCtrlData c; sceCtrlPeekBufferPositive(0, &c, 1); if (c.buttons & 0xffff) g_lastKey = hostUs(); *lx = c.lx; *ly = c.ly; *rx = c.rx; *ry = c.ry; return (c.buttons & 0xf0f9) | (c.buttons & SCE_CTRL_LTRIGGER ? 0x400 : 0) | (c.buttons & SCE_CTRL_RTRIGGER ? 0x800 : 0);
}
int main()
{
    scePowerSetArmClockFrequency(444); scePowerSetBusClockFrequency(222); scePowerSetGpuClockFrequency(222); scePowerSetGpuXbarClockFrequency(166); sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    hostLog("Fire Pro Wrestling Returns, Vita build " __DATE__ " " __TIME__ "; CPU %d MHz GPU %d MHz", scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency());
    { extern void spuCheck(); spuCheck(); }
    if (!gxInit()) { hostLog("graphics did not start"); sceKernelDelayThread(2000000); sceKernelExitProcess(0); } hostLog("graphics ready: %u KB main, %u KB video memory", gx_mainMem / 1024, gx_vramMem / 1024);
    { extern void vidWarm(); vidWarm(); }
    sceKernelChangeThreadPriority(SCE_KERNEL_THREAD_ID_SELF, 80); sceKernelChangeThreadCpuAffinityMask(SCE_KERNEL_THREAD_ID_SELF, SCE_KERNEL_CPU_MASK_USER_1); rtBoot();
    hostThread("wpr_vsync", 4, 1, 16 * 1024, [] { sceKernelChangeThreadPriority(SCE_KERNEL_THREAD_ID_SELF, 80); for (;;) { sceDisplayWaitVblankStart(); rtVsync(); } }); // on its own, so that writing the log can never delay a picture
    sceKernelChangeThreadPriority(SCE_KERNEL_THREAD_ID_SELF, 170);
    uint64_t t0 = hostUs(), i0 = 0; unsigned f0 = 0, n = 0;
    for (;;)
    {
        sceDisplayWaitVblankStart(); { static unsigned f, same; if (gx_flips != f) { f = gx_flips; same = 0; } else if (++same == 4 || same == 10 || same == 16 || same == 22) { extern void gxStuck(unsigned); extern std::atomic<uint64_t> g_lastKey; if (rtMode() || same >= 10) { gxStuck(same); if (same == 4) hostLog("clocks: CPU %d GPU %d bus %d crossbar %d MHz; last button %u s ago", scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetBusClockFrequency(), scePowerGetGpuXbarClockFrequency(), (unsigned)((hostUs() - g_lastKey.load()) / 1000000)); } } else if (same == 12 || same == 30 || same == 60 || same == 120) rtStall(same); } // what the game is doing whenever the picture stands still
        if (++n % 300 == 0)
        {
            const uint64_t t = hostUs(), id = rt_idleUs.load(); const double s = (t - t0) / 1e6; char g[760]; gxReport(g, sizeof g); SceKernelFreeMemorySizeInfo m; m.size = sizeof m; sceKernelGetFreeMemorySize(&m); const double fps = (gx_flips - f0) / s, busy = 100.0 - (id - i0) / 1e4 / s;
            static uint64_t gb, gw; const uint64_t b1 = rt_gsBusy.load(), w1 = rt_gsWait.load(); const double nf = gx_flips - f0 ? gx_flips - f0 : 1; const bool say = fps < 57 || n % 3600 == 0; /* the card is written to only when something is off, or once a minute */ gxLate(); { static int k; if (busy > 85 || ++k % 12 == 0) rtWho(); } if (say) { static int z; z = gx_flips == f0 ? z + 1 : 0; if (z == 2 || z == 20) rtDump(); } if (say) { extern std::atomic<uint64_t> rt_smUs; extern std::atomic<unsigned> rt_smN; if (rt_pokes) hostLog("stress: cut in %u times", rt_pokes); hostLog("threads changed places %u times; copying colour tables %u us per picture", rt_preempts, (unsigned)(rt_smUs.exchange(0) / std::max(1u, rt_smN.exchange(0)))); } { extern unsigned rt_noRoom, rt_snapN; extern uint64_t rt_snapUs; if (say && rt_snapN) hostLog("menus: copying commands and letter sheets %u us per picture, %u found no room", (unsigned)(rt_snapUs / rt_snapN), rt_noRoom); rt_snapUs = 0; rt_snapN = rt_noRoom = 0; } { extern unsigned rt_waited; if (say && rt_waited) { hostLog("the game waited %u times before writing into a letter sheet that was still being drawn", rt_waited); rt_waited = 0; } } { extern std::atomic<unsigned> rt_cardUs, rt_cardKB; const unsigned u = rt_cardUs.exchange(0), kb = rt_cardKB.exchange(0); if (kb > 1024) hostLog("card: %u KB in %u ms, %.1f MB/s", kb, u / 1000, kb * 1024.0 / (u ? u : 1)); } { extern unsigned gx_wrongSheet; if (gx_wrongSheet) { hostLog("the old check would have shown a wrong letter sheet %u times", gx_wrongSheet); gx_wrongSheet = 0; } } { extern unsigned gx_wouldMiss, gx_sheets; static unsigned m, k; if (gx_sheets != k) { hostLog("%u letter sheets changed; a quarter check would have shown %u of them too late", gx_sheets - k, gx_wouldMiss - m); k = gx_sheets; m = gx_wouldMiss; } } { extern uint32_t spu_unpack, spu_blocks; if (say) hostLog("sound: unpacking %.3f ms per picture, %u blocks per picture, %u mixes", spu_unpack / 300e3, spu_blocks / 300, spu_mixes); spu_unpack = spu_blocks = 0; } if (say) hostLog("%s %.1f fps, game core %.0f%%, drawing core %.0f%% (per picture: game %.2f ms, drawing %.2f ms, game waited for drawing %.2f ms), sound %.2f ms, %.1f voices (most %u); free main %d KB video %d KB; %s", fps < 59.0 && busy > 95 ? "[CPU-bound]" : "", fps, busy - (w1 - gw) / 1e4 / s, (b1 - gb) / 1e4 / s, (busy * 1e4 * s - (w1 - gw)) / nf / 1e3, (b1 - gb) / nf / 1e3, (w1 - gw) / nf / 1e3, spu_us / 300e3, (double)spu_sum / std::max(1u, (unsigned)spu_mixes), spu_top, m.size_user / 1024, m.size_cdram / 1024, g); t0 = t; i0 = id; f0 = gx_flips; gb = b1; gw = w1; spu_us = 0; spu_sum = spu_mixes = spu_top = 0; if (vid_n) { if (say) hostLog("movie: %u pictures, %.2f ms each in the video hardware", vid_n.load(), vid_us.load() / 1e3 / vid_n.load()); vid_n = 0; vid_us = 0; }
        }
    }
}
