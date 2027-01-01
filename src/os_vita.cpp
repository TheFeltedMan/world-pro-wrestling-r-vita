#include <string>
#include "os.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <psp2/io/fcntl.h>
#include <psp2/audioout.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
HostSem::HostSem() : h((void *)(intptr_t)sceKernelCreateSema("wpr", 0, 0, 1000000, nullptr)) {}
void HostSem::post() { sceKernelSignalSema((SceUID)(intptr_t)h, 1); }
void HostSem::wait() { sceKernelWaitSema((SceUID)(intptr_t)h, 1, nullptr); }
bool HostSem::waitUs(uint64_t us) { SceUInt t = (SceUInt)us; return sceKernelWaitSema((SceUID)(intptr_t)h, 1, &t) >= 0; }
static int vitaPrio(int p) { const int v = 0x10000100 - p * 8; return v > 0x1000011F ? 0x1000011F : v; } // 31 steps below normal is the lowest the system accepts
static int entry(SceSize, void *a) { std::function<void()> *f = *(std::function<void()> **)a; (*f)(); delete f; return sceKernelExitDeleteThread(0); }
void hostThread(const char *name, int prio, int core, size_t stack, std::function<void()> f)
{
    auto *p = new std::function<void()>(std::move(f)); const SceUID t = sceKernelCreateThread(name, entry, vitaPrio(prio), stack, 0, 0x10000 << core, nullptr); if (t < 0) { hostLog("thread %s failed %08x", name, t); return; } sceKernelStartThread(t, sizeof p, &p);
}
uint64_t hostUs() { return sceKernelGetProcessTimeWide(); }
void hostSleepUs(uint64_t us) { sceKernelDelayThread((SceUInt)us); }
static FILE *g_log; static SceUID g_logM = -1; static std::string g_logText; static bool g_logWriter;
void hostLog(const char *f, ...)
{
    char b[1200]; va_list v; va_start(v, f); vsnprintf(b, sizeof b, f, v); va_end(v); if (g_logM < 0) { sceIoMkdir("ux0:data/wpr", 0777); g_logM = sceKernelCreateMutex("log", 0, 0, nullptr); for (int i = 5; i >= 1; --i) { char o[48], n[48]; if (i > 1) snprintf(o, sizeof o, "ux0:data/wpr/log-%d.txt", i - 1); else snprintf(o, sizeof o, "ux0:data/wpr/log.txt"); snprintf(n, sizeof n, "ux0:data/wpr/log-%d.txt", i); sceIoRemove(n); sceIoRename(o, n); } /* keep the last five runs */ g_log = fopen("ux0:data/wpr/log.txt", "w"); }
    // Lines are only collected here; a thread of the lowest priority takes them to the card. One line could take 0.4-0.9 s on a busy card, and the game stood still if it was the one writing.
    char c[1240]; const int n = snprintf(c, sizeof c, "[%8.3f] %s\n", hostUs() / 1e6, b); sceKernelLockMutex(g_logM, 1, nullptr); if (g_logText.size() < (256u << 10)) g_logText.append(c, n); const bool start = !g_logWriter; g_logWriter = true; sceKernelUnlockMutex(g_logM, 1);
    if (start) hostThread("wpr_log", -4, 1, 32 * 1024, [] { for (;;) { hostSleepUs(2000000); std::string t; sceKernelLockMutex(g_logM, 1, nullptr); t.swap(g_logText); sceKernelUnlockMutex(g_logM, 1); if (g_log && !t.empty()) { fwrite(t.data(), 1, t.size(), g_log); fflush(g_log); } } });
}
void hostPrio(uint64_t t, int p) { sceKernelChangeThreadPriority((SceUID)t, vitaPrio(p)); }
uint64_t hostCpu(uint64_t t) { SceKernelThreadInfo i; memset(&i, 0, sizeof i); i.size = sizeof i; return sceKernelGetThreadInfo((SceUID)t, &i) < 0 ? 0 : i.runClocks; }
uint64_t hostSelf() { return sceKernelGetThreadId(); }
void hostFp() { uint32_t v; __asm__ volatile("vmrs %0, fpscr\n orr %0, %0, #0x1c00000\n vmsr fpscr, %0" : "=r"(v)); } // round toward zero, flush tiny numbers
const char *hostDir() { return "ux0:data/wpr/"; }
void hostAudio(void (*mix)(int16_t *, int))
{
    const int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, 256, 48000, SCE_AUDIO_OUT_MODE_STEREO); if (port < 0) { hostLog("audio port failed %08x", port); return; } int vol[2] = {SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB}; sceAudioOutSetVolume(port, (SceAudioOutChannelFlag)(SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH), vol);
    hostThread("wpr_audio", 4, 1, 64 * 1024, [=] { static int16_t b[2][512] __attribute__((aligned(64))); for (int k = 0;; k ^= 1) { mix(b[k], 256); sceAudioOutOutput(port, b[k]); } }); // the call returns when the previous block has been taken
}
