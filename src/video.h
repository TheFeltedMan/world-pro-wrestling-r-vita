#pragma once
#include <atomic>
#include <cstdint>
// Movies: H.264 files played by the Vita's video hardware, one picture each time the game asks for one.
bool vidOpen(uint32_t sector, int w, int h); // false when there is no file for this movie
bool vidNext();                // decodes the next picture; false at the end
void vidClose();
void vidMix(int16_t *out, int n); // adds the movie's own sound track to the output
void vidTarget(const uint8_t *to, uint32_t tiles); // the game's own buffer this picture stands for
bool vidIn(const uint8_t *tile); uint8_t *vidFind(const uint8_t *tile, bool &first); // the finished picture a 16x16 tile belongs to, if any
extern std::atomic<uint8_t *> vid_frame; // 640x448 RGBA, ready for the GPU
extern int vid_w, vid_h; // size of the movie being played
extern std::atomic<uint32_t> vid_us, vid_n;
