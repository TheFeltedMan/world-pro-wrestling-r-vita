#pragma once
#include <cstddef>
#include <cstdint>
// One vertex as sent to the GPU
struct GsVtx { float x, y, z; float s, t, q; uint32_t rgba; float fog; };
struct GsState // everything that forces a new draw call when it changes
{
    uint64_t tex0, clamp, alpha, test, frame, zbuf, scissor, tex1; uint32_t flags; // flags: 1 textured 2 fog 4 blend 8 uv-coords 16 gouraud 32 fba 64 pabe 128 colclamp
    uint32_t texa, fogcol;
};
void gsBegin();                                                   // backend: called before the first draw of a frame
void beDraw(const GsState &s, const GsVtx *v, uint32_t n);        // triangle list
void beLines(const GsState &s, const GsVtx *v, uint32_t n);
uint8_t *beUploadBegin(uint32_t bp, uint32_t bw, uint32_t psm, int x, int y, int w, int h, size_t bytes); // where to put the pixels (rows packed)
void beUploadEnd();
void beUploadWhole(uint32_t bp, uint32_t bw, uint32_t psm, int x, int y, int w, int h, const uint8_t *d, size_t bytes); // same, when all pixels are at hand
void beCopy(uint32_t sbp, uint32_t sbw, uint32_t spsm, uint32_t dbp, uint32_t dbw, uint32_t dpsm, int sx, int sy, int dx, int dy, int w, int h);
void beFlip(uint64_t dispfb, uint64_t display);
