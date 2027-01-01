// Support for tools/lean.py output. PC build runs inside the PS2Recomp runtime; Vita build stands alone.
#pragma once
#include <cstdint>
#include <cstring>
#include <cmath>
#define L_LIKELY(x) __builtin_expect(!!(x), 1)
typedef uint16_t __attribute__((may_alias)) a_u16; typedef uint32_t __attribute__((may_alias)) a_u32; typedef uint64_t __attribute__((may_alias, aligned(4))) a_u64; typedef float __attribute__((may_alias)) a_f32;
static inline int32_t L_F2I(float f) { int32_t i; memcpy(&i, &f, 4); return i; }
static inline float L_I2F(uint32_t i) { float f; memcpy(&f, &i, 4); return f; }

#ifdef LEAN_VITA
struct LeanCtx { uint64_t lo[32]; uint64_t hi[32]; float f[32]; };
#define LO(i) ctx->lo[i]
#define HI(i) ctx->hi[i]
#define FR(i) ctx->f[i]
#define LP uint8_t *const ram, LeanCtx *const ctx
#define LEAN(a) extern "C" void lean_##a(LP)
#define LEAN_END
typedef void (*LeanFn)(LP);
extern "C" LeanFn leanLookup(uint32_t pc); uint64_t leanSlowR(LeanCtx *, uint32_t a, int n); void leanSlowW(LeanCtx *, uint32_t a, uint64_t v, int n);
#define CALL(t, s, n) L_CAT(t)
#define CALLR(t, s, n) leanLookup(t)(ram, ctx)
#define TAIL(t) do { L_CAT(t); return; } while (0)
#define TAILR(t) do { leanLookup(t)(ram, ctx); return; } while (0)
#define L_CAT(t) leanDirect<t>(ram, ctx)
template <uint32_t T> void leanDirect(LP); extern "C" void leanMissing(uint32_t pc);
#define RET(t) do { (void)(t); return; } while (0)
#define L_SLOWR(a, n) leanSlowR(ctx, a, n)
#define L_SLOWW(a, v, n) leanSlowW(ctx, a, v, n)
// Speed first: plain VFP arithmetic; divide by zero gives the PS2's largest number.
static inline float L_ADD(float a, float b) { return a + b; } static inline float L_SUB(float a, float b) { return a - b; } static inline float L_MUL(float a, float b) { return a * b; }
static inline float L_DIVF(float a, float b) { return L_LIKELY(b != 0.0f) ? a / b : L_I2F(0x7f7fffffu | ((L_F2I(a) ^ L_F2I(b)) & 0x80000000u)); }
static inline float L_SQRT(float a) { return __builtin_sqrtf(__builtin_fabsf(a)); }
static inline int32_t L_CVTW(float a) { return (int32_t)a; } // VCVT truncates and clamps
static inline float L_CVTS(int32_t a) { return (float)a; } // FPSCR is set to round toward zero, as on the PS2
#else
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#define LO(i) (((a_u64 *)&ctx->r[i])[0])
#define HI(i) (((a_u64 *)&ctx->r[i])[1])
#define FR(i) ctx->f[i]
#define LP uint8_t *const ram, R5900Context *const ctx, PS2Runtime *const runtime
#define LEAN(a) void lean_##a(LP)
#define LEAN_END
#define CALL(t, s, n) if (!runtime->dispatchGuestBranch(ram, ctx, t##u, s##u, n##u, PS2Runtime::GuestBranchKind::DirectCall, "JAL")) return
#define CALLR(t, s, n) if (!runtime->dispatchGuestBranch(ram, ctx, t, s##u, n##u, PS2Runtime::GuestBranchKind::IndirectCall, "JALR")) return
#define TAILR(t) do { ctx->pc = (t); runtime->lookupFunction(t)(ram, ctx, runtime); return; } while (0)
#define TAIL(t) do { ctx->pc = t##u; runtime->lookupFunction(t##u)(ram, ctx, runtime); return; } while (0)
#define RET(t) do { ctx->pc = (t); return; } while (0)
static __attribute__((noinline)) uint64_t leanSlowR(LP, uint32_t a, int n) { uint8_t *rdram = ram; return n == 8 ? READ64(a) : n == 4 ? READ32(a) : n == 2 ? READ16(a) : READ8(a); }
static __attribute__((noinline)) void leanSlowW(LP, uint32_t a, uint64_t v, int n) { uint8_t *rdram = ram; if (n == 8) WRITE64(a, v); else if (n == 4) WRITE32(a, (uint32_t)v); else if (n == 2) WRITE16(a, (uint16_t)v); else WRITE8(a, (uint8_t)v); }
#define L_SLOWR(a, n) leanSlowR(ram, ctx, runtime, a, n)
#define L_SLOWW(a, v, n) leanSlowW(ram, ctx, runtime, a, v, n)
static inline float L_ADD(float a, float b) { return FPU_ADD_S(a, b); } static inline float L_SUB(float a, float b) { return FPU_SUB_S(a, b); } static inline float L_MUL(float a, float b) { return FPU_MUL_S(a, b); }
static inline float L_DIVF(float a, float b) { return ps2_fdiv(a, b); } static inline float L_SQRT(float a) { return ps2_fsqrt(a); }
static inline int32_t L_CVTW(float a) { return FPU_CVT_W_S(a); } static inline float L_CVTS(int32_t a) { return FPU_CVT_S_W(a); }
#endif
static inline float L_ABS(float a) { return L_I2F(L_F2I(a) & 0x7fffffff); } static inline float L_NEG(float a) { return L_I2F(L_F2I(a) ^ 0x80000000u); }
static inline float L_MAX(float a, float b) { return a > b ? a : b; } static inline float L_MIN(float a, float b) { return a < b ? a : b; }

// Main memory is anything below 32 MB; everything else (scratchpad, uncached views, hardware) takes the slow path.
#define L_INRAM(a) L_LIKELY(!((a) & 0xFE000000u))
#define L_RD(name, T, n) static inline T name##_(uint8_t *ram, uint32_t a) { return *(T *)(ram + a); }
L_RD(l8, uint8_t, 1) L_RD(l16, a_u16, 2) L_RD(l32, a_u32, 4) L_RD(l64, a_u64, 8)
#define L_R(fn, a, n) ({ const uint32_t a_ = (a); L_INRAM(a_) ? fn(ram, a_) : (decltype(fn(ram, a_)))L_SLOWR(a_, n); })
#define L_W(T, a, v, n) do { const uint32_t a_ = (a); const T v_ = (T)(v); if (L_INRAM(a_)) *(T *)(ram + a_) = v_; else L_SLOWW(a_, v_, n); } while (0)
#define R8(a) L_R(l8_, a, 1)
#define R16(a) L_R(l16_, a, 2)
#define R32(a) L_R(l32_, a, 4)
#define R64(a) L_R(l64_, a, 8)
#define RF(a) L_I2F(R32(a))
#define W8(a, v) L_W(uint8_t, a, v, 1)
#define W16(a, v) L_W(a_u16, a, v, 2)
#define W32(a, v) L_W(a_u32, a, v, 4)
#define W64(a, v) L_W(a_u64, a, v, 8)
#define WF(a, v) W32(a, (uint32_t)L_F2I(v))
// Stack accesses are always main memory
#define R8S(a) l8_(ram, a)
#define R16S(a) l16_(ram, a)
#define R32S(a) l32_(ram, a)
#define R64S(a) l64_(ram, a)
#define RFS(a) L_I2F(R32S(a))
#define W8S(a, v) (*(uint8_t *)(ram + (a)) = (uint8_t)(v))
#define W16S(a, v) (*(a_u16 *)(ram + (a)) = (uint16_t)(v))
#define W32S(a, v) (*(a_u32 *)(ram + (a)) = (uint32_t)(v))
#define W64S(a, v) (*(a_u64 *)(ram + (a)) = (uint64_t)(v))
#define WFS(a, v) W32S(a, (uint32_t)L_F2I(v))
#define L_DIV(a, b, q, m) do { const int32_t x_ = (a), y_ = (b); if (y_ == 0) { q = (int64_t)(x_ < 0 ? 1 : -1); m = (int64_t)x_; } else if (y_ == -1) { q = (int64_t)(int32_t)(0u - (uint32_t)x_); m = 0; } else { q = (int64_t)(x_ / y_); m = (int64_t)(x_ % y_); } } while (0)
#define L_DIVU(a, b, q, m) do { const uint32_t x_ = (a), y_ = (b); if (y_ == 0) { q = ~0ull; m = (int64_t)(int32_t)x_; } else { q = (int64_t)(int32_t)(x_ / y_); m = (int64_t)(int32_t)(x_ % y_); } } while (0)
#define L_S8 (((ad) & 7u) * 8u)
#define L_S4 (((ad) & 3u) * 8u)
#define L_LWL(ram_, ctx_, a, r) ({ const uint32_t ad = (a); const uint32_t w_ = R32(ad & ~3u); (uint64_t)(int64_t)(int32_t)(((uint32_t)(r) & (0x00FFFFFFu >> L_S4)) | (w_ << (24u - L_S4))); })
#define L_LWR(ram_, ctx_, a, r) ({ const uint32_t ad = (a); const uint32_t w_ = R32(ad & ~3u); const uint64_t o_ = (r); L_S4 ? ((o_ & 0xFFFFFFFF00000000ull) | (((uint32_t)o_ & (0xFFFFFF00u << (24u - L_S4))) | (w_ >> L_S4))) : (uint64_t)(int64_t)(int32_t)w_; })
#define L_LDL(ram_, ctx_, a, r) ({ const uint32_t ad = (a); const uint64_t w_ = R64(ad & ~7u); (uint64_t)(((r) & (0x00FFFFFFFFFFFFFFull >> L_S8)) | (w_ << (56u - L_S8))); })
#define L_LDR(ram_, ctx_, a, r) ({ const uint32_t ad = (a); const uint64_t w_ = R64(ad & ~7u); (uint64_t)(((r) & (0xFFFFFFFFFFFFFF00ull << (56u - L_S8))) | (w_ >> L_S8)); })
#define L_SWL(ram_, ctx_, a, r) do { const uint32_t ad = (a); W32(ad & ~3u, (R32(ad & ~3u) & (0xFFFFFF00u << L_S4)) | ((uint32_t)(r) >> (24u - L_S4))); } while (0)
#define L_SWR(ram_, ctx_, a, r) do { const uint32_t ad = (a); W32(ad & ~3u, (R32(ad & ~3u) & (0x00FFFFFFu >> (24u - L_S4))) | ((uint32_t)(r) << L_S4)); } while (0)
#define L_SDL(ram_, ctx_, a, r) do { const uint32_t ad = (a); W64(ad & ~7u, (R64(ad & ~7u) & (0xFFFFFFFFFFFFFF00ull << L_S8)) | ((r) >> (56u - L_S8))); } while (0)
#define L_SDR(ram_, ctx_, a, r) do { const uint32_t ad = (a); W64(ad & ~7u, (R64(ad & ~7u) & (0x00FFFFFFFFFFFFFFull >> (56u - L_S8))) | ((r) << L_S8)); } while (0)

// ---- 128-bit packed integers ----
struct L_Q { uint64_t a, b; };
#define L_PK(name, T, n, expr) static inline L_Q name(L_Q s_, L_Q t_) { T s[n], t[n], d[n]; memcpy(s, &s_, 16); memcpy(t, &t_, 16); for (int i = 0; i < n; ++i) d[i] = (T)(expr); L_Q q; memcpy(&q, d, 16); return q; }
L_PK(L_PADDW, uint32_t, 4, s[i] + t[i]) L_PK(L_PSUBW, uint32_t, 4, s[i] - t[i]) L_PK(L_PADDH, uint16_t, 8, s[i] + t[i]) L_PK(L_PSUBH, uint16_t, 8, s[i] - t[i]) L_PK(L_PADDB, uint8_t, 16, s[i] + t[i]) L_PK(L_PSUBB, uint8_t, 16, s[i] - t[i])
L_PK(L_PCGTW, int32_t, 4, s[i] > t[i] ? -1 : 0) L_PK(L_PCGTH, int16_t, 8, s[i] > t[i] ? -1 : 0) L_PK(L_PCGTB, int8_t, 16, s[i] > t[i] ? -1 : 0) L_PK(L_PCEQW, int32_t, 4, s[i] == t[i] ? -1 : 0) L_PK(L_PCEQH, int16_t, 8, s[i] == t[i] ? -1 : 0) L_PK(L_PCEQB, int8_t, 16, s[i] == t[i] ? -1 : 0)
L_PK(L_PADDUW, uint32_t, 4, s[i] + t[i] < s[i] ? 0xffffffffu : s[i] + t[i]) L_PK(L_PADDUH, uint16_t, 8, s[i] + t[i] > 0xffff ? 0xffff : s[i] + t[i]) L_PK(L_PADDUB, uint8_t, 16, s[i] + t[i] > 0xff ? 0xff : s[i] + t[i])
L_PK(L_PMAXW, int32_t, 4, s[i] > t[i] ? s[i] : t[i]) L_PK(L_PMAXH, int16_t, 8, s[i] > t[i] ? s[i] : t[i]) L_PK(L_PMINW, int32_t, 4, s[i] < t[i] ? s[i] : t[i]) L_PK(L_PMINH, int16_t, 8, s[i] < t[i] ? s[i] : t[i])
L_PK(L_PEXTLW, uint32_t, 4, i & 1 ? s[i / 2] : t[i / 2]) L_PK(L_PEXTUW, uint32_t, 4, i & 1 ? s[2 + i / 2] : t[2 + i / 2]) L_PK(L_PEXTLH, uint16_t, 8, i & 1 ? s[i / 2] : t[i / 2]) L_PK(L_PEXTUH, uint16_t, 8, i & 1 ? s[4 + i / 2] : t[4 + i / 2]) L_PK(L_PEXTLB, uint8_t, 16, i & 1 ? s[i / 2] : t[i / 2]) L_PK(L_PEXTUB, uint8_t, 16, i & 1 ? s[8 + i / 2] : t[8 + i / 2])
L_PK(L_PPACW, uint32_t, 4, i < 2 ? t[i * 2] : s[i * 2 - 4]) L_PK(L_PPACH, uint16_t, 8, i < 4 ? t[i * 2] : s[i * 2 - 8]) L_PK(L_PPACB, uint8_t, 16, i < 8 ? t[i * 2] : s[i * 2 - 16])
L_PK(L_PEXT5, uint32_t, 4, ((t[i] & 0x1f) << 3) | ((t[i] & 0x3e0) << 6) | ((t[i] & 0x7c00) << 9) | ((t[i] & 0x8000) << 16)) L_PK(L_PPAC5, uint32_t, 4, ((t[i] >> 3) & 0x1f) | ((t[i] >> 6) & 0x3e0) | ((t[i] >> 9) & 0x7c00) | ((t[i] >> 16) & 0x8000))
L_PK(L_PREVH, uint16_t, 8, t[(i & 4) | (3 - (i & 3))]) L_PK(L_PCPYH, uint16_t, 8, t[i & 4]) L_PK(L_PEXEW, uint32_t, 4, t[i == 0 ? 2 : i == 2 ? 0 : i]) L_PK(L_PEXCW, uint32_t, 4, t[i == 1 ? 2 : i == 2 ? 1 : i]) L_PK(L_PROT3W, uint32_t, 4, t[i == 3 ? 3 : (i + 1) % 3])
static inline L_Q L_PCPYLD(L_Q s, L_Q t) { return {t.a, s.a}; } static inline L_Q L_PCPYUD(L_Q s, L_Q t) { return {s.b, t.b}; } static inline L_Q L_PAND(L_Q s, L_Q t) { return {s.a & t.a, s.b & t.b}; } static inline L_Q L_PXOR(L_Q s, L_Q t) { return {s.a ^ t.a, s.b ^ t.b}; } static inline L_Q L_POR(L_Q s, L_Q t) { return {s.a | t.a, s.b | t.b}; } static inline L_Q L_PNOR(L_Q s, L_Q t) { return {~(s.a | t.a), ~(s.b | t.b)}; }
#define L_PS(name, T, n, expr) static inline L_Q name(L_Q t_, int k) { T t[n], d[n]; memcpy(t, &t_, 16); for (int i = 0; i < n; ++i) d[i] = (T)(expr); L_Q q; memcpy(&q, d, 16); return q; }
L_PS(L_PSLLH, uint16_t, 8, t[i] << (k & 15)) L_PS(L_PSRLH, uint16_t, 8, t[i] >> (k & 15)) L_PS(L_PSRAH, int16_t, 8, t[i] >> (k & 15)) L_PS(L_PSLLW, uint32_t, 4, t[i] << k) L_PS(L_PSRLW, uint32_t, 4, t[i] >> k) L_PS(L_PSRAW, int32_t, 4, t[i] >> k)

// ---- vector unit (VU0 macro mode). Vita: NEON (nearest rounding, 4 lanes per instruction). PC: SSE. ----
#define L_PLZCW(x) ({ const uint64_t p_ = (x); const int32_t a_ = (int32_t)p_, b_ = (int32_t)(p_ >> 32); (uint64_t)(uint32_t)(__builtin_clrsb(a_)) | ((uint64_t)(uint32_t)__builtin_clrsb(b_) << 32); })
#ifdef __ARM_NEON
#include <arm_neon.h>
typedef float32x4_t V4F;
#define VADD(a, b) vaddq_f32(a, b)
#define VSUB(a, b) vsubq_f32(a, b)
#define VMUL(a, b) vmulq_f32(a, b)
#define VMAX(a, b) vmaxq_f32(a, b)
#define VMIN(a, b) vminq_f32(a, b)
#define VABS(a) vabsq_f32(a)
#define VBC(a, i) vdupq_n_f32(vgetq_lane_f32(a, i))
#define VGET(a, i) vgetq_lane_f32(a, i)
#define VQ() vdupq_n_f32(vq)
#define VI() vdupq_n_f32(vi)
#define VYZX(a) ({ const V4F a_ = (a); const V4F r_ = vextq_f32(a_, a_, 1); vsetq_lane_f32(vgetq_lane_f32(a_, 0), r_, 2); })
#define VZXY(a) ({ const V4F a_ = (a); vcombine_f32(vset_lane_f32(vgetq_lane_f32(a_, 0), vdup_lane_f32(vget_high_f32(a_), 0), 1), vdup_lane_f32(vget_low_f32(a_), 1)); })
#define VMR32(a) ({ const V4F a_ = (a); vextq_f32(a_, a_, 1); })
#define VLD_(p) vld1q_f32((const float *)(p))
#define VST_(p, v) vst1q_f32((float *)(p), v)
#define VLO(v) vgetq_lane_u64(vreinterpretq_u64_f32(v), 0)
#define VHI(v) vgetq_lane_u64(vreinterpretq_u64_f32(v), 1)
#define VMK(l, h) vreinterpretq_f32_u64(vcombine_u64(vcreate_u64(l), vcreate_u64(h)))
#define VFTOI(a, n) vreinterpretq_f32_s32((n) ? vcvtq_n_s32_f32(a, (n) ? (n) : 1) : vcvtq_s32_f32(a))
#define VITOF(a, n) ((n) ? vcvtq_n_f32_s32(vreinterpretq_s32_f32(a), (n) ? (n) : 1) : vcvtq_f32_s32(vreinterpretq_s32_f32(a)))
static const uint32_t __attribute__((aligned(16))) v_mask[16][4] = {
#else
#include <immintrin.h>
typedef __m128 V4F;
#ifdef LEAN_PLAYER // the player runs scalar maths rounding toward zero like the Vita build, but NEON always rounds to nearest
static const unsigned vNear_ = 0x9fc0; extern unsigned vZero_;
#define V_OP(ins, a, b) ({ V4F r_ = (a); const V4F b_ = (b); __asm__ volatile("ldmxcsr %2\n " ins " %1, %0\n ldmxcsr %3" : "+x"(r_) : "x"(b_), "m"(vNear_), "m"(vZero_)); r_; })
#define VADD(a, b) V_OP("addps", a, b)
#define VSUB(a, b) V_OP("subps", a, b)
#define VMUL(a, b) V_OP("mulps", a, b)
#else
#define VADD(a, b) _mm_add_ps(a, b)
#define VSUB(a, b) _mm_sub_ps(a, b)
#define VMUL(a, b) _mm_mul_ps(a, b)
#endif
#define VMAX(a, b) _mm_max_ps(a, b)
#define VMIN(a, b) _mm_min_ps(a, b)
#define VABS(a) _mm_andnot_ps(_mm_set1_ps(-0.0f), a)
#define VBC(a, i) ({ const V4F a_ = (a); _mm_shuffle_ps(a_, a_, (i) * 0x55); })
#define VGET(a, i) ({ const V4F a_ = (a); _mm_cvtss_f32(_mm_shuffle_ps(a_, a_, (i) * 0x55)); })
#define VQ() _mm_set1_ps(vq)
#define VI() _mm_set1_ps(vi)
#define VYZX(a) ({ const V4F a_ = (a); _mm_shuffle_ps(a_, a_, _MM_SHUFFLE(3, 0, 2, 1)); })
#define VZXY(a) ({ const V4F a_ = (a); _mm_shuffle_ps(a_, a_, _MM_SHUFFLE(3, 1, 0, 2)); })
#define VMR32(a) ({ const V4F a_ = (a); _mm_shuffle_ps(a_, a_, _MM_SHUFFLE(0, 3, 2, 1)); })
#define VLD_(p) _mm_loadu_ps((const float *)(p))
#define VST_(p, v) _mm_storeu_ps((float *)(p), v)
#define VLO(v) (uint64_t)_mm_cvtsi128_si64(_mm_castps_si128(v))
#define VHI(v) (uint64_t)_mm_extract_epi64(_mm_castps_si128(v), 1)
#define VMK(l, h) _mm_castsi128_ps(_mm_set_epi64x((long long)(h), (long long)(l)))
static inline V4F VFTOI(V4F a, int n) { float f[4]; int32_t o[4]; _mm_storeu_ps(f, a); for (int i = 0; i < 4; ++i) { const double d = (double)f[i] * (double)(1 << n); o[i] = d >= 2147483647.0 ? INT32_MAX : d <= -2147483648.0 ? INT32_MIN : (int32_t)d; } return _mm_castsi128_ps(_mm_loadu_si128((__m128i *)o)); }
static inline V4F VITOF(V4F a, int n) { int32_t o[4]; float f[4]; _mm_storeu_si128((__m128i *)o, _mm_castps_si128(a)); for (int i = 0; i < 4; ++i) f[i] = (float)o[i] / (float)(1 << n); return _mm_loadu_ps(f); }
static const uint32_t __attribute__((aligned(16))) v_mask[16][4] = {
#endif
#define M_(d) {(d) & 8 ? ~0u : 0u, (d) & 4 ? ~0u : 0u, (d) & 2 ? ~0u : 0u, (d) & 1 ? ~0u : 0u}
    M_(0), M_(1), M_(2), M_(3), M_(4), M_(5), M_(6), M_(7), M_(8), M_(9), M_(10), M_(11), M_(12), M_(13), M_(14), M_(15)};
#ifdef __ARM_NEON
#define VSEL(m, old, nw) ({ const V4F n_ = (nw), o_ = (old); (m) == 14 ? vsetq_lane_f32(vgetq_lane_f32(o_, 3), n_, 3) : (m) == 1 ? vsetq_lane_f32(vgetq_lane_f32(n_, 3), o_, 3) : vbslq_f32(vld1q_u32(v_mask[m]), n_, o_); })
#else
#define VSEL(m, old, nw) _mm_blendv_ps(old, nw, _mm_load_ps((const float *)v_mask[m]))
#endif
static const float __attribute__((aligned(16))) v_zero[4] = {0, 0, 0, 1};
#define V0 VLD_(v_zero)
#define VZ VLD_(v_mask[0])
#define VL(a) ({ const uint32_t q_ = (a) & ~15u; L_INRAM(q_) ? VLD_(ram + q_) : ({ const uint64_t l_ = L_SLOWR(q_, 8), h_ = L_SLOWR(q_ + 8, 8); VMK(l_, h_); }); })
#define VLS(a) VLD_(ram + ((a) & ~15u))
#define VS(a, v) do { const uint32_t q_ = (a) & ~15u; const V4F s_ = (v); if (L_INRAM(q_)) VST_(ram + q_, s_); else { L_SLOWW(q_, VLO(s_), 8); L_SLOWW(q_ + 8, VHI(s_), 8); } } while (0)
#define VSS(a, v) VST_(ram + ((a) & ~15u), v)
static inline float L_VDIV(float a, float b) { return L_LIKELY(b != 0.0f) ? a / b : L_I2F(0x7f7fffffu | ((L_F2I(a) ^ L_F2I(b)) & 0x80000000u)); }
static inline float L_VSQRT(float a) { return __builtin_sqrtf(__builtin_fabsf(a)); }
static inline float L_VRSQRT(float a, float b) { const float s = __builtin_sqrtf(__builtin_fabsf(b)); return L_LIKELY(s != 0.0f) ? a / s : L_I2F(0x7f7fffffu | ((L_F2I(a) ^ L_F2I(b)) & 0x80000000u)); }

#ifdef LEAN_VITA
#include "direct.inc"
#endif
