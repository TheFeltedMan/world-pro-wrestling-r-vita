// Small host layer: threads, semaphores, clock. PC and PS Vita.
#pragma once
#include <cstdint>
#include <functional>
struct HostSem { void *h; HostSem(); void post(); void wait(); bool waitUs(uint64_t us); };
void hostThread(const char *name, int prio, int core, size_t stack, std::function<void()> f); // detached
uint64_t hostUs();
void hostSleepUs(uint64_t us);
void hostLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
uint64_t hostSelf();
void hostPrio(uint64_t thread, int prio); // same scale as hostThread
uint64_t hostCpu(uint64_t thread); // microseconds it has run so far
void hostFp(); // PS2 rounding for the calling thread
const char *hostDir(); // folder holding FPR.ROM and the game program
void hostAudio(void (*mix)(int16_t *out, int samples)); // starts 48 kHz stereo output on its own thread
