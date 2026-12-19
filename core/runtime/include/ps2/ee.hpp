#pragma once

#include <cstdint>
#include "ps2/unpack.hpp"

#if defined(PS2_FAST_FLOAT) && defined(__arm__)
#define PS2_EE_ARM 1
namespace ps2 { struct Cpu; }
register std::uint8_t *ps2_hsp __asm__("r8");
register std::int32_t ps2_budget __asm__("r9");
register std::uint8_t *ps2_ram __asm__("r10");
register ps2::Cpu *ps2_cpu __asm__("r11");
#define CPU (*ps2_cpu)
#define RAM ps2_ram
#define HSP ps2_hsp
#define BUDGET ps2_budget
#else
namespace ps2 { struct Cpu; }
struct Ps2Here { ps2::Cpu *cpu; std::uint8_t *ram, *hsp; };
extern constinit thread_local Ps2Here ps2_here;
#define CPU (*ps2_here.cpu)
#define RAM (ps2_here.ram)
#define HSP (ps2_here.hsp)
#define BUDGET (ps2_here.cpu->budget)
#endif

#include "beside_steps.hpp"
#include "generated.hpp"

#include <bit>
#include <cstring>

#define SPR (RAM - ps2::kPadBefore)
#undef PS2_VU0_LANE
#ifdef PS2_FAST_FLOAT
#define PS2_VU0_LANE(reg, n) vu::Lane<n>{CPU.vu0.vf[reg]}
#else
#define PS2_VU0_LANE(reg, n) CPU.vu0.vf[reg].w[n]
#endif

#if defined(__clang__)
#define TAIL [[clang::musttail]]
#else
#define TAIL [[gnu::musttail]]
#endif

namespace ps2 {
extern Cpu g_cpu;
bool leave_out_picture(const Cpu &c);
bool send_picture(std::uint32_t geometry, std::uint32_t textures);
void about_to_paint(const Cpu &c);
void about_to_unpack(std::uint32_t object);
std::int32_t quick_copy();
std::int32_t quick_fill();
bool quick_letter(std::uint32_t reader, std::uint32_t stream_class, std::int32_t but);
std::int32_t quick_replace();
std::int32_t quick_replace_same();
std::int32_t quick_compare();
std::int32_t quick_differ();
std::int32_t quick_length();
std::int32_t quick_detail();
std::int32_t quick_lock();
std::int32_t quick_unlock();
std::int32_t quick_lock_plain();
std::int32_t quick_unlock_plain();
std::int32_t quick_order();
bool quick_order_differs();
std::uint32_t quick_take(std::uint32_t at);
std::int32_t quick_code(bool decode, std::uint32_t factors, std::uint32_t backwards, std::uint32_t sums);
std::uint32_t quick_search(std::uint32_t node, std::uint32_t end, std::uint32_t value, std::int32_t &cost);
namespace side {
std::int32_t cars(int group, std::uint32_t world, std::uint32_t first, std::uint32_t count);
extern bool g_unfinished;
void go_on();
bool sounds(std::uint32_t race, std::uint32_t camera, std::uint32_t cars);
extern bool g_elsewhere;
extern bool g_sounds;
void join();
}
namespace ipu {
bool play_macroblocks(std::uint32_t sp, std::uint32_t total);
void skip_filler();
namespace film { bool send(std::uint32_t object, std::uint32_t width, std::uint32_t top, std::uint32_t bottom); }
namespace film { bool still(std::uint32_t about, std::uint32_t to); bool send_still(std::uint32_t object); }
}
}

namespace gen {
std::int32_t native_registers(std::uint32_t back);
std::int32_t native_send_registers(std::uint32_t back);
std::int32_t native_list_registers(std::uint32_t back);
std::int32_t native_geometry(std::uint32_t back);
std::int32_t native_line(std::uint32_t back);
std::int32_t native_voice(std::uint32_t back);
bool native_voices(std::uint32_t at, std::uint32_t low, std::uint32_t high, std::uint32_t least, std::int32_t &cost);
bool native_corners(const std::uint8_t *from, std::uint32_t count, std::uint32_t &any, std::uint32_t &all);
}

extern "C" {
std::uint32_t ps2_call(std::uint32_t target, std::uint32_t back);
std::uint32_t ps2_jump(std::uint32_t target);
[[gnu::cold]] std::uint32_t ps2_unwind(std::uint32_t pc);
[[gnu::cold]] std::uint32_t ps2_bail(std::uint32_t pc, std::uint32_t plain);
std::uint32_t ps2_syscall(std::uint32_t pc);
[[gnu::cold]] std::uint32_t ps2_stop(std::uint32_t pc, const char *what);
void ps2_trace(std::uint32_t target);
std::uint32_t ps2_dev_ld8(std::uint32_t a);
std::uint32_t ps2_dev_ld16(std::uint32_t a);
std::uint32_t ps2_dev_ld32(std::uint32_t a);
std::uint64_t ps2_dev_ld64(std::uint32_t a);
void ps2_dev_ld128(std::uint32_t a, ps2::Reg128 *v);
void ps2_dev_st8(std::uint32_t a, std::uint32_t v);
void ps2_dev_st16(std::uint32_t a, std::uint32_t v);
void ps2_dev_st32(std::uint32_t a, std::uint32_t v);
void ps2_dev_st64(std::uint32_t a, std::uint32_t low, std::uint32_t high);
void ps2_dev_st128(std::uint32_t a, const ps2::Reg128 *v);
}

namespace ps2::ee {

using u8 = std::uint8_t;
using s8 = std::int8_t;
using u16 = std::uint16_t;
using s16 = std::int16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;

struct Function {
    u32 at;
    u32 (*run)(u32 back);
    u32 first, count;
};
void register_functions(const Function *functions, u32 count, const u16 *entries);

#define PS2_EE_INLINE [[gnu::always_inline]] inline

typedef u8 ram8 __attribute__((may_alias));
typedef s8 rams8 __attribute__((may_alias));
typedef u16 ram16 __attribute__((may_alias));
typedef s16 rams16 __attribute__((may_alias));
typedef u32 ram32 __attribute__((may_alias));
typedef u64 ram64 __attribute__((may_alias, aligned(4)));
typedef u8x16 ram128 __attribute__((may_alias));

#define RAMSIZE 0x02000000u
#define LD8(p) (*(const ram8 *)(p))
#define LDS8(p) (*(const rams8 *)(p))
#define LD16(p) (*(const ram16 *)(p))
#define LDS16(p) (*(const rams16 *)(p))
#define LD32(p) (*(const ram32 *)(p))
#define LD64(p) (*(const ram64 *)(p))
#define LDQ(p) (*(const ram128 *)((std::uintptr_t)(p) & ~(std::uintptr_t)15))
#ifdef PS2_EE_ARM
PS2_EE_INLINE void NOTE(const void *p) { (RAM - ps2::kNotesBefore)[note_of(p)] = (u8)(std::uintptr_t)ps2_cpu; }
#else
PS2_EE_INLINE void NOTE(const void *p) { (RAM - ps2::kNotesBefore)[note_of(p)] = 1; }
#endif
#define ST8(p, v) (NOTE(p), *(ram8 *)(p) = (u8)(v))
#define ST16(p, v) (NOTE(p), *(ram16 *)(p) = (u16)(v))
#define ST32(p, v) (NOTE(p), *(ram32 *)(p) = (v))
#define ST64(p, l, h) (NOTE(p), *(ram64 *)(p) = PAIR(l, h))
#define STQ(p, v) (NOTE(p), *(ram128 *)((std::uintptr_t)(p) & ~(std::uintptr_t)15) = (v))
#define SS8(p, v) (*(ram8 *)(p) = (u8)(v))
#define SS16(p, v) (*(ram16 *)(p) = (u16)(v))
#define SS32(p, v) (*(ram32 *)(p) = (v))
#define SS64(p, l, h) (*(ram64 *)(p) = PAIR(l, h))
#define SSQ(p, v) (*(ram128 *)((std::uintptr_t)(p) & ~(std::uintptr_t)15) = (v))
#define QZERO (u8x16{})
#ifdef PS2_EE_TOUCH
}
extern "C" void ps2_touch_read(const void *p, unsigned bytes, const char *who);
extern "C" void ps2_touch_write(const void *p, unsigned bytes, const char *who);
namespace ps2 { void touch_part(std::uint32_t function); }
namespace ps2::ee {
#undef LD8
#undef LDS8
#undef LD16
#undef LDS16
#undef LD32
#undef LD64
#undef ST8
#undef ST16
#undef ST32
#undef ST64
#undef LDQ
#undef STQ
#undef SS8
#undef SS16
#undef SS32
#undef SS64
#undef SSQ
#define SS8 ST8
#define SS16 ST16
#define SS32 ST32
#define SS64 ST64
#define SSQ STQ
#define LD8(p) (ps2_touch_read(p, 1, __func__), *(const ram8 *)(p))
#define LDS8(p) (ps2_touch_read(p, 1, __func__), *(const rams8 *)(p))
#define LD16(p) (ps2_touch_read(p, 2, __func__), *(const ram16 *)(p))
#define LDS16(p) (ps2_touch_read(p, 2, __func__), *(const rams16 *)(p))
#define LD32(p) (ps2_touch_read(p, 4, __func__), *(const ram32 *)(p))
#define LD64(p) (ps2_touch_read(p, 8, __func__), *(const ram64 *)(p))
#define ST8(p, v) (ps2_touch_write(p, 1, __func__), *(ram8 *)(p) = (u8)(v))
#define ST16(p, v) (ps2_touch_write(p, 2, __func__), *(ram16 *)(p) = (u16)(v))
#define ST32(p, v) (ps2_touch_write(p, 4, __func__), *(ram32 *)(p) = (v))
#define ST64(p, l, h) (ps2_touch_write(p, 8, __func__), *(ram64 *)(p) = PAIR(l, h))
#define LDQ(p) (ps2_touch_read((const void *)((std::uintptr_t)(p) & ~(std::uintptr_t)15), 16, __func__), *(const ram128 *)((std::uintptr_t)(p) & ~(std::uintptr_t)15))
#define STQ(p, v) (ps2_touch_write((const void *)((std::uintptr_t)(p) & ~(std::uintptr_t)15), 16, __func__), *(ram128 *)((std::uintptr_t)(p) & ~(std::uintptr_t)15) = (v))
#endif

#define SX(v) ((u32)((s32)(v) >> 31))
PS2_EE_INLINE u64 PAIR(u32 low, u32 high) { return (u64)high << 32 | low; }
#ifdef PS2_EE_STALE
}
extern "C" bool ps2_stale[160];
extern "C" void ps2_stale_read(const char *function, int line, unsigned at);
namespace ps2::ee {
inline unsigned stale_at(const u32 *p) { return (unsigned)(p - ps2::g_cpu.r[0].w) / 2; }
#define STALE(p) (ps2_stale[stale_at(p)] = true)
#define FRESH(p) (ps2_stale[stale_at(p)] = false)
#define USED(p) ((void)LDL(p))
#define LDL_ASIDE(p) ((p)[0])
#define LDL(p) (ps2_stale[stale_at(p)] ? (ps2_stale_read(__func__, __LINE__, stale_at(p)), (p)[0]) : (p)[0])
#else
#define LDL(p) ((p)[0])
#endif
#define LDH(p) ((p)[1])
#define STL(p, v) ((p)[0] = (v))
#define STN(p, v) ps2::ee::store_narrow(p, v)
#define STD(p, l, h) ((p)[0] = (l), (p)[1] = (h))
#ifdef PS2_EE_STALE
PS2_EE_INLINE void store_narrow(u32 *p, u32 v) { p[0] = v, p[1] = SX(v); ps2_stale[stale_at(p)] = false; }
#undef STD
#define STD(p, l, h) ((p)[0] = (l), (p)[1] = (h), ps2_stale[stale_at(p)] = false)
#else
PS2_EE_INLINE void store_narrow(u32 *p, u32 v) { p[0] = v, p[1] = SX(v); }
#endif

PS2_EE_INLINE u32 LDU32(const u8 *p) { u32 v; std::memcpy(&v, p, 4); return v; }
PS2_EE_INLINE u64 LDU64(const u8 *p) { u32 v[2]; std::memcpy(&v[0], p, 4); std::memcpy(&v[1], p + 4, 4); return PAIR(v[0], v[1]); }
PS2_EE_INLINE void STU32(u8 *p, u32 v) { NOTE(p), NOTE(p + 3); std::memcpy(p, &v, 4); }
PS2_EE_INLINE void STU64(u8 *p, u64 v) { const u32 w[2] = {(u32)v, (u32)(v >> 32)}; NOTE(p), NOTE(p + 7); std::memcpy(p, &w[0], 4); std::memcpy(p + 4, &w[1], 4); }

inline u32 word_part(const u8 *p) { return (u32)(std::uintptr_t)p & 3u; }
inline u32 double_part(const u8 *p) { return (u32)(std::uintptr_t)p & 7u; }
inline u32 LWL(u32 old, const u8 *p) {
    const u32 shift = (3u - word_part(p)) * 8u, mem = LD32(p - word_part(p));
    return (mem << shift) | (old & (u32)mask_below(shift));
}
inline u64 LWR(u32 old, u32 high, const u8 *p) {
    const u32 shift = word_part(p) * 8u, mem = LD32(p - word_part(p)), v = (mem >> shift) | (old & ~(u32)mask_below(32 - shift));
    return shift ? PAIR(v, high) : PAIR(v, SX(v));
}
inline u64 LDLEFT(u64 old, const u8 *p) {
    const u32 shift = (7u - double_part(p)) * 8u;
    return (LD64(p - double_part(p)) << shift) | (old & mask_below(shift));
}
inline u64 LDRIGHT(u64 old, const u8 *p) {
    const u32 shift = double_part(p) * 8u;
    return (LD64(p - double_part(p)) >> shift) | (old & ~mask_below(64 - shift));
}
inline void SWL(u32 v, u8 *p) {
    const u32 shift = (3u - word_part(p)) * 8u;
    u8 *const at = p - word_part(p);
    ST32(at, (v >> shift) | (LD32(at) & ~(u32)mask_below(32 - shift)));
}
inline void SWR(u32 v, u8 *p) {
    const u32 shift = word_part(p) * 8u;
    u8 *const at = p - word_part(p);
    ST32(at, (v << shift) | (LD32(at) & (u32)mask_below(shift)));
}
inline void SDL(u64 v, u8 *p) {
    const u32 shift = (7u - double_part(p)) * 8u;
    u8 *const at = p - double_part(p);
    NOTE(at);
    *(ram64 *)at = (v >> shift) | (LD64(at) & ~mask_below(64 - shift));
}
inline void SDR(u64 v, u8 *p) {
    const u32 shift = double_part(p) * 8u;
    u8 *const at = p - double_part(p);
    NOTE(at);
    *(ram64 *)at = (v << shift) | (LD64(at) & mask_below(shift));
}

extern "C" u8 *ps2_far_pointer_c(u32 a);
extern "C" u8 *ps2_any_pointer_c(u32 a);
#ifdef PS2_EE_ARM
PS2_EE_INLINE u8 *FAR_POINTER(u32 a) {
    register u32 r __asm__("r0") = a;
    __asm__("mov ip, lr\n\tbl ps2_far_pointer\n\tmov lr, ip" : "+r"(r) : : "ip", "cc");
    return reinterpret_cast<u8 *>(r);
}
[[gnu::always_inline, gnu::cold]] inline u8 *ANY_POINTER(u32 a) {
    register u32 r __asm__("r0") = a;
    __asm__("mov ip, lr\n\tbl ps2_any_pointer\n\tmov lr, ip" : "+r"(r) : : "ip", "cc");
    return reinterpret_cast<u8 *>(r);
}
#define FIXED(p) (p)
#else
PS2_EE_INLINE u8 *FAR_POINTER(u32 a) { return ps2_far_pointer_c(a); }
PS2_EE_INLINE u8 *ANY_POINTER(u32 a) { return ps2_any_pointer_c(a); }
#define FIXED(p) (p)
#endif
#define SP ((u32)(HSP - RAM))
PS2_EE_INLINE u8 *stack_pointer(u32 v) { return v < RAMSIZE ? RAM + v : FAR_POINTER(v); }
#define SETSP(v) (HSP = ps2::ee::stack_pointer(v))

#define DEV8(a) ps2_dev_ld8(a)
#define DEV16(a) ps2_dev_ld16(a)
#define DEV32(a) ps2_dev_ld32(a)
#define DEV64(a) ps2_dev_ld64(a)
inline u8x16 DEV128(u32 a) { Reg128 v; ps2_dev_ld128(a, &v); return v.ub16; }
#define DEVST8(a, v) ps2_dev_st8(a, v)
#define DEVST16(a, v) ps2_dev_st16(a, v)
#define DEVST32(a, v) ps2_dev_st32(a, v)
#define DEVST64(a, l, h) ps2_dev_st64(a, l, h)
inline void DEVSTQ(u32 a, u8x16 q) { Reg128 v; v.ub16 = q; ps2_dev_st128(a, &v); }

#ifdef PS2_SEEN
extern "C" std::uint32_t ps2_seen[];
#define SEEN(a) ++ps2_seen[((a) - 0x100000u) >> 2];
#else
#define SEEN(a)
#endif
#define EE_COLD __attribute__((cold, unused));
#define EE_UNUSED [[gnu::cold]]
#define EE_OFTEN [[gnu::hot]]

#define CALL(t, back) ps2_call(t, back)
#define JUMP(t) ps2_jump(t)
#define UNWIND(pc) ps2_unwind(pc)
#define BAIL(pc, plain) ps2_bail(pc, plain)
#define SYSCALL(pc) ps2_syscall(pc)
#define STOP(pc, what) ps2_stop(pc, what)
#define TRACE(t) ps2_trace(t)
#ifdef PS2_EE_ARM
PS2_EE_INLINE bool TIMEUP() {
    register u32 r __asm__("r0");
    __asm__ volatile("mov ip, lr\n\tbl ps2_timeup\n\tmov lr, ip" : "=r"(r), "+r"(ps2_budget) : : "ip", "cc", "memory");
    return r;
}
#define PS2_EE_SYNC(call) (CPU.budget = BUDGET, (call), BUDGET = CPU.budget)
#define CHARGE(n) do { if ((n) < 4096) __asm__("subw %0, %0, %1" : "+r"(ps2_budget) : "i"((n) & 4095)); else ps2_budget -= (n); } while (0)
#else
#define CHARGE(n) (BUDGET -= (n))
PS2_EE_INLINE bool TIMEUP() { return preempt(CPU); }
#define PS2_EE_SYNC(call) (call)
#endif
inline u32 MFC0(u32 reg, u32 sel) { u32 v; PS2_EE_SYNC(v = mfc0(CPU, reg, sel)); return v; }
inline void MTC0(u32 reg, u32 v) { PS2_EE_SYNC(mtc0(CPU, reg, v)); }
inline void INTERRUPTS(bool on) { PS2_EE_SYNC(set_interrupts(CPU, on)); }
inline void CALLMS(u32 a) { PS2_EE_SYNC(vcallms(CPU, a)); }

PS2_EE_INLINE void DIVIDE_(u32 s, u32 t, u32 &low, u32 &high) {
    const s32 n = (s32)s, m = (s32)t;
    if (m == 0) [[unlikely]] low = n < 0 ? 1u : ~0u, high = s;
    else if (m == -1) [[unlikely]] low = 0u - s, high = 0;
    else { const s32 q = n / m; low = (u32)q, high = (u32)(n - q * m); }
}
PS2_EE_INLINE void DIVIDEU_(u32 s, u32 t, u32 &low, u32 &high) {
    if (t == 0) [[unlikely]] low = ~0u, high = s;
    else { const u32 q = s / t; low = q, high = s - q * t; }
}
#define DIVIDE(s, t, low, high) ps2::ee::DIVIDE_(s, t, low, high)
#define DIVIDEU(s, t, low, high) ps2::ee::DIVIDEU_(s, t, low, high)

#define LDCC() (((CPU.fcr31 >> 23) & 1u) != 0)
#define STCC(v) (CPU.fcr31 = (CPU.fcr31 & ~kFpuCondition) | ((u32)(v) << 23))

#ifdef PS2_EE_ARM
using F = float;
PS2_EE_INLINE F ASF(u32 v) { return std::bit_cast<float>(v); }
PS2_EE_INLINE u32 BITS(F v) { return std::bit_cast<u32>(v); }
#define LDF(p) (*(const ramf *)(p))
#define STF(p, v) (NOTE(p), *(ramf *)(p) = (v))
#define SSF(p, v) (*(ramf *)(p) = (v))
typedef float ramf __attribute__((may_alias));
PS2_EE_INLINE F FADD(F a, F b) { return a + b; }
PS2_EE_INLINE F FSUB(F a, F b) { return a - b; }
PS2_EE_INLINE F FMUL(F a, F b) { return a * b; }
PS2_EE_INLINE F FNEG(F a) { return -a; }
PS2_EE_INLINE F FABS(F a) { return __builtin_fabsf(a); }
PS2_EE_INLINE F FSQRT(F a) { F r; __asm__("vsqrt.f32 %0, %1" : "=t"(r) : "t"(__builtin_fabsf(a))); return r; }
PS2_EE_INLINE F FDIV(F a, F b) {
    if (!(BITS(b) & 0x7F800000u)) [[unlikely]] { CPU.fcr31 |= 0x30000u; return ASF(((BITS(a) ^ BITS(b)) & 0x80000000u) | fp::kHuge); }
    return a / b;
}
PS2_EE_INLINE F FRSQRT(F a, F b) {
    if (!(BITS(b) & 0x7F800000u)) [[unlikely]] { CPU.fcr31 |= 0x30000u; return ASF((BITS(a) & 0x80000000u) | fp::kHuge); }
    return a / FSQRT(b);
}
PS2_EE_INLINE F FTOI(F a) { F r; __asm__("vcvt.s32.f32 %0, %1" : "=t"(r) : "t"(a)); return r; }
PS2_EE_INLINE F ITOF(F a) { F r; __asm__("vcvt.f32.s32 %0, %1" : "=t"(r) : "t"(a)); return r; }
#define PS2_EE_COMPARE(flag, exact) \
    bool yes, odd; \
    __asm__("vcmp.f32 %2, %3\n\tvmrs APSR_nzcv, fpscr" : "=@cc" flag(yes), "=@ccvs"(odd) : "t"(a), "t"(b)); \
    if (odd) [[unlikely]] yes = exact; \
    return yes;
PS2_EE_INLINE bool FEQ(F a, F b) { PS2_EE_COMPARE("eq", fp::key(BITS(a)) == fp::key(BITS(b))) }
PS2_EE_INLINE bool FLT(F a, F b) { PS2_EE_COMPARE("mi", fp::key(BITS(a)) < fp::key(BITS(b))) }
PS2_EE_INLINE bool FLE(F a, F b) { PS2_EE_COMPARE("ls", fp::key(BITS(a)) <= fp::key(BITS(b))) }
PS2_EE_INLINE F FMAX(F a, F b) { return FLE(b, a) ? a : b; }
PS2_EE_INLINE F FMIN(F a, F b) { return FLE(a, b) ? a : b; }
#else
using F = u32;
#define ASF(v) (v)
#define BITS(v) (v)
#define LDF(p) LD32(p)
#define STF(p, v) ST32(p, v)
#define SSF(p, v) SS32(p, v)
#ifdef PS2_LIKE_VFP
#define PS2_LIKE(name, what) inline u32 name(u32 a, u32 b) { float x = std::bit_cast<float>(a); const float y = std::bit_cast<float>(b); __asm__(what " %1, %0" : "+x"(x) : "x"(y)); return std::bit_cast<u32>(x); }
PS2_LIKE(FADD, "addss")
PS2_LIKE(FSUB, "subss")
PS2_LIKE(FMUL, "mulss")
#undef PS2_LIKE
#else
#define FADD(a, b) fp::add(a, b)
#define FSUB(a, b) fp::sub(a, b)
#define FMUL(a, b) fp::mul(a, b)
#endif
#define FNEG(a) ((a) ^ fp::kSign)
#define FABS(a) ((a) & fp::kAbs)
#define FSQRT(a) fp::sqrt(a)
inline F FDIV(F a, F b) { const fp::Result r = fp::div(a, b); if (r.invalid) CPU.fcr31 |= 0x30000u; return r.value; }
inline F FRSQRT(F a, F b) { const fp::Result r = fp::rsqrt(a, b); if (r.invalid) CPU.fcr31 |= 0x30000u; return r.value; }
#define FTOI(a) fp::cvt_w_s(a)
#define ITOF(a) fp::cvt_s_w(a)
#define FEQ(a, b) (fp::key(a) == fp::key(b))
#define FLT(a, b) (fp::key(a) < fp::key(b))
#define FLE(a, b) (fp::key(a) <= fp::key(b))
#define FMAX(a, b) fp::max(a, b)
#define FMIN(a, b) fp::min(a, b)
#endif

}
