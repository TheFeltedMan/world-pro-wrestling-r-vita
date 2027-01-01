#pragma once
#include "lean.h"
#include "os.h"
#include <atomic>
extern uint8_t *g_ram, *g_spad; extern std::atomic<uint32_t> g_vsyncs;
void rtBoot();            // loads the game and starts its main thread
void rtVsync();           // call once per display refresh (any thread)
uint32_t rtPad(uint8_t *lx, uint8_t *ly, uint8_t *rx, uint8_t *ry); // PS2 button bits, 1 = pressed (host supplies)
// graphics side (gs.cpp)
void gsPacket(const uint8_t *data, uint32_t qwc); // GIF data, called on the game thread
void gsPriv(uint32_t reg, uint64_t v);            // 0x12000000 register writes
void gsFlip();                                    // the game swapped its display buffers

// System calls of the game run to their end before the game's threads may change places. ctx tells which thread is calling.
struct LeanCtx; void kEnter(LeanCtx *); void kLeave(LeanCtx *);
struct KGuard { LeanCtx *c; KGuard(LeanCtx *x) : c(x) { kEnter(x); } ~KGuard() { kLeave(c); } };
