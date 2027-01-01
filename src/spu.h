#pragma once
#include <cstdint>
// The PS2's sound chip: 48 voices playing 4-bit compressed samples from 2 MB of its own memory.
void spuSetParam(uint32_t reg, uint32_t v);  // register numbers as the game's sound library uses them: core | voice*2 | what<<8
uint32_t spuGetParam(uint32_t reg);
void spuSetSwitch(uint32_t reg, uint32_t v); // key on 0x15xx, key off 0x16xx, sample ended 0x17xx
uint32_t spuGetSwitch(uint32_t reg);
void spuSetAddr(uint32_t reg, uint32_t v);   // start 0x20, loop 0x21, playing position 0x22
uint32_t spuGetAddr(uint32_t reg);
void spuWrite(uint32_t addr, const uint8_t *d, uint32_t n);
void spuMix(int16_t *out, int n);            // n stereo samples at 48 kHz
extern uint32_t spu_active; extern uint64_t spu_us; extern uint32_t spu_sum, spu_mixes, spu_top;
