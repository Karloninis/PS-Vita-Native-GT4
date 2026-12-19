#include "ps2/ee.hpp"
#include "ps2/system.hpp"
#include "beside.hpp"
#include "kernel.hpp"
#include "side.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ps2 {

void interpret(Cpu &c, std::uint32_t, std::uint32_t depth);
void interpret_piece(Cpu &c);

namespace ee {

namespace {

const Function *g_functions = nullptr;
std::uint32_t g_count = 0;
const std::uint16_t *g_entries = nullptr;
std::map<std::uint32_t, std::uint64_t> g_bails;

const Function *function_of(std::uint32_t pc) {
    const Function *const end = g_functions + g_count;
    const Function *const f = std::upper_bound(g_functions, end, pc, [](std::uint32_t a, const Function &x) { return a < x.at; });
    return f == g_functions ? nullptr : f - 1;
}

bool find(std::uint32_t pc, const Function *&f, std::uint32_t &with) {
    if (pc & 3u) return false;
    f = function_of(pc);
    if (!f) return false;
    if (f->at == pc) {
        with = g_cpu.r[31].w[0];
        return true;
    }
    const std::uint32_t offset = (pc - f->at) >> 2;
    if (offset > 0xFFFFu) return false;
    const std::uint16_t *const from = g_entries + f->first, *const to = from + f->count, *const e = std::lower_bound(from, to, static_cast<std::uint16_t>(offset));
    if (e == to || *e != offset) return false;
    with = static_cast<std::uint32_t>(e - from) * 2u + 1u;
    return true;
}

}

void register_functions(const Function *functions, std::uint32_t count, const std::uint16_t *entries) {
    g_functions = functions;
    g_count = count;
    g_entries = entries;
#ifdef PS2_EE_ARM
    forget_calls(g_ram);
#endif
}

extern "C" const Function *ps2_function_at(std::uint32_t pc) {
    const Function *const f = (pc & 3u) ? nullptr : function_of(pc);
    return f && f->at == pc ? f : nullptr;
}

#ifdef PS2_EE_ARM
#define HERE g_ram
#else
#define HERE RAM
#endif
extern "C" std::uint8_t *ps2_far_pointer_c(std::uint32_t a) {
    if (a + 0x1000u - kScratchpadBase < kScratchpadSize + 0x2000u) return HERE - kPadBefore + static_cast<std::int32_t>(a - kScratchpadBase);
    if ((a >> 28 == 2 || a >> 28 == 3) && (a & 0x0FFFFFFFu) < kRamSize) return HERE + (a & 0x0FFFFFFFu);
    return nullptr;
}

extern "C" {
alignas(64) std::uint8_t ps2_nowhere[0x20000];
std::uint32_t ps2_lost[3];
}
extern "C" std::uint8_t *ps2_any_pointer_c(std::uint32_t a) {
    if (std::uint8_t *const p = ps2_far_pointer_c(a)) return p;
    ps2_lost[0] = a;
    ++ps2_lost[2];
    static std::set<std::uint32_t> seen;
    if (seen.size() < 40 && seen.insert(a).second) std::fprintf(stderr, "[ee] frame %llu: a pointer to %08X\n", static_cast<unsigned long long>(frame_count()), static_cast<unsigned>(a));
    return ps2_nowhere + 0x10000 + (a & 63u);
}

bool to_nowhere(Cpu &c, std::uint32_t pc) {
    const auto nowhere = [](std::uint32_t a) { return (a & 0x1FFFFFFFu) < 0x1000u || (a & 0x1FFFFFFFu) >= kRamSize; };
    if (!nowhere(pc) || nowhere(c.r[31].w[0])) return false;
    static unsigned said = 0;
    if (said++ < 20) std::fprintf(stderr, "[ee] frame %llu: a call to %08X, where nothing is, from %08X\n", static_cast<unsigned long long>(frame_count()), static_cast<unsigned>(pc), static_cast<unsigned>(c.r[31].w[0]));
    c.r[2].sd[0] = 0;
    return true;
}

extern "C" std::uint32_t ps2_interpret_from(std::uint32_t pc, std::uint32_t plain, Cpu *cpu) {
    for (; plain; plain &= plain - 1u) {
        Reg128 &r = cpu->r[__builtin_ctz(plain)];
        r.sd[0] = static_cast<std::int32_t>(r.w[0]);
    }
    if (cpu != &g_cpu) return side::is(*cpu) ? side::hand_back(*cpu, pc) : beside::hand_back(*cpu, pc);
    static const bool tell = std::getenv("PS2_BAILS");
    if (tell && ++g_bails[pc] == 1) std::fprintf(stderr, "[ee] frame %llu: the interpreter helps out at %08X (ra %08X)\n", static_cast<unsigned long long>(frame_count()), pc, g_cpu.r[31].w[0]);
    if (to_nowhere(g_cpu, pc)) {
        g_cpu.pc = g_cpu.r[31].w[0] | kUnwind;
        return 1;
    }
    g_cpu.pc = pc;
    interpret_piece(g_cpu);
    return g_cpu.pc & kUnwind;
}

void report() {
    std::vector<std::pair<std::uint64_t, std::uint32_t>> v;
    for (const auto &[pc, n] : g_bails) v.emplace_back(n, pc);
    std::sort(v.rbegin(), v.rend());
    for (std::size_t i = 0; i < v.size() && i < 60; ++i) std::fprintf(stderr, "[ee] %llu times to the interpreter at %08X\n", static_cast<unsigned long long>(v[i].first), v[i].second);
}

}

bool translated(std::uint32_t pc) {
    const ee::Function *f;
    std::uint32_t with;
    return ee::find(pc, f, with);
}
bool has_code(std::uint32_t pc) { return translated(pc); }

#ifdef PS2_EE_ARM
extern "C" std::uint32_t ps2_enter(std::uint32_t (*run)(std::uint32_t), std::uint32_t with);
static_assert(offsetof(Cpu, r) == 0 && sizeof(Reg128) == 16 && offsetof(Cpu, pc) == 548 && offsetof(Cpu, budget) == 552, "thunks_ee.S counts on this");

struct Known { std::uint32_t at; std::uint32_t (*run)(std::uint32_t); };
constexpr std::uint32_t kKnown = 2048;
static_assert(sizeof(Known) == 8 && kNotesBefore == 0x38000 && kCallsBefore == 0x18000 && kPadBefore == 0x6000 && kCallsBefore - kKnown * 8 >= kPadBefore + 0x1000, "thunks_ee.S counts on this");
void ee::forget_calls(std::uint8_t *memory) {
    Known *const known = reinterpret_cast<Known *>(before(memory, kCallsBefore));
    for (std::uint32_t k = 0; k < kKnown; ++k) known[k] = {1, nullptr};
}
extern "C" std::uint32_t (*ps2_function_run(std::uint32_t at))(std::uint32_t) {
    const ee::Function *const f = ee::ps2_function_at(at);
    return f ? f->run : nullptr;
}
extern "C" std::uint32_t (*ps2_call_miss(std::uint32_t at, std::uint8_t *memory))(std::uint32_t) {
    std::uint32_t (*const run)(std::uint32_t) = ps2_function_run(at);
    if (run && side::g_on && memory == g_ram) side::found(at, run);
    else if (run) reinterpret_cast<Known *>(before(memory, kCallsBefore))[at >> 3 & (kKnown - 1)] = {at, run};
    return run;
}
void ee::know(std::uint32_t at, std::uint32_t (*run)(std::uint32_t)) { reinterpret_cast<Known *>(before(g_ram, kCallsBefore))[at >> 3 & (kKnown - 1)] = {at, run}; }
extern "C" std::uint32_t ps2_enter_with(std::uint32_t (*run)(std::uint32_t), std::uint32_t with, Cpu *cpu, std::uint8_t *memory);
#else
}
constinit thread_local Ps2Here ps2_here{&ps2::g_cpu, ps2::g_ram, nullptr};
namespace ps2 {
static std::uint32_t ps2_enter_with(std::uint32_t (*run)(std::uint32_t), std::uint32_t with, Cpu *cpu, std::uint8_t *memory) {
    const Ps2Here before = ps2_here;
    ps2_here = {cpu, memory, nullptr};
    HSP = ee::stack_pointer(cpu->r[29].w[0]);
    const std::uint32_t r = run(with);
    cpu->r[29].sd[0] = static_cast<std::int32_t>(HSP - memory);
    ps2_here = before;
    return r;
}
const std::uint8_t *ee::stack_now() { return HSP; }
static std::uint32_t ps2_enter(std::uint32_t (*run)(std::uint32_t), std::uint32_t with) {
    std::uint8_t *const before = HSP;
    HSP = ee::stack_pointer(g_cpu.r[29].w[0]);
    const std::uint32_t r = run(with);
    g_cpu.r[29].sd[0] = static_cast<std::int32_t>(HSP - g_ram);
    HSP = before;
    return r;
}
#endif

void dispatch(Cpu &c, std::uint32_t, std::uint32_t) {
    const std::uint32_t pc = c.pc;
    if (pc & kUnwind) return;
    if (pc == kHandlerReturn || pc == kIdle) return;
    static struct { std::uint32_t pc; const ee::Function *f; std::uint32_t with; } known[256];
    auto &k = known[(pc >> 2 ^ pc >> 10) & 255u];
    if (k.pc == pc) {
        if (!ps2_enter(k.f->run, k.with ? k.with : c.r[31].w[0])) c.pc = c.r[31].w[0];
        return;
    }
    const ee::Function *f;
    std::uint32_t with;
    if (!ee::find(pc, f, with)) {
        static std::set<std::uint32_t> seen;
        if (seen.insert(pc).second && !g_options.misses_path.empty())
            if (std::FILE *const m = std::fopen(g_options.misses_path.c_str(), "a")) {
                std::fprintf(m, "0x%08X\n", static_cast<unsigned>(pc));
                std::fclose(m);
            }
        if (ee::to_nowhere(c, pc)) {
            c.pc = c.r[31].w[0];
            return;
        }
        interpret(c, 0, 0);
        return;
    }
    k = {pc, f, f->at == pc ? 0 : with};
    if (!ps2_enter(f->run, with)) c.pc = c.r[31].w[0];
}

bool ee::run_with(Cpu &c, std::uint8_t *memory, std::uint32_t target) {
    const ee::Function *const f = ee::ps2_function_at(target);
    if (!f) return beside::hand_back(c, target), false;
    return !ps2_enter_with(f->run, c.r[31].w[0], &c, memory);
}
bool ee::run_there(Cpu &c, std::uint8_t *memory, std::uint32_t (*run)(std::uint32_t)) { return !ps2_enter_with(run, c.r[31].w[0], &c, memory); }
std::uint32_t (*ee::run_of(std::uint32_t at))(std::uint32_t) {
    const ee::Function *const f = ee::ps2_function_at(at);
    return f ? f->run : nullptr;
}

void call(Cpu &c, std::uint32_t target, std::uint32_t) {
    c.pc = target;
    dispatch(c, 0, 0);
}

void stop(Cpu &c, std::uint32_t pc, const char *what) {
    std::fprintf(stderr, "[ee] stopped at 0x%08X: %s\n", static_cast<unsigned>(pc), what);
    halt(what);
    c.pc = pc | kUnwind;
}
void probe(Cpu &, std::uint32_t) {}
void breakpoint(Cpu &c, std::uint32_t pc) { std::fprintf(stderr, "[ee] break at 0x%08X (ra 0x%08X)\n", static_cast<unsigned>(pc), static_cast<unsigned>(c.r[31].w[0])); }
void trap(Cpu &c, std::uint32_t pc) { std::fprintf(stderr, "[ee] trap at 0x%08X (ra 0x%08X)\n", static_cast<unsigned>(pc), static_cast<unsigned>(c.r[31].w[0])); }

bool select_program(const std::string &) { return true; }
const std::string &active_program() {
    static const std::string none;
    return none;
}

}

using namespace ps2;

#ifdef PS2_EE_ARM
#define EE_CALL(name) name##_c
#else
#define EE_CALL(name) name
namespace {
void out() { CPU.r[29].sd[0] = static_cast<std::int32_t>(HSP - RAM); }
void in() { HSP = ee::stack_pointer(CPU.r[29].w[0]); }
}
extern "C" std::uint32_t ps2_call(std::uint32_t target, std::uint32_t back) {
    if (const ee::Function *const f = ee::ps2_function_at(target)) return f->run(back);
    CPU.r[31].sd[0] = static_cast<std::int32_t>(back);
    return ps2_bail(target, 0);
}
extern "C" std::uint32_t ps2_jump(std::uint32_t target) {
    if (const ee::Function *const f = ee::ps2_function_at(target)) return f->run(CPU.r[31].w[0]);
    return ps2_unwind(target);
}
extern "C" std::uint32_t ps2_unwind(std::uint32_t pc) {
    CPU.pc = pc | kUnwind;
    return 1;
}
extern "C" std::uint32_t ps2_bail(std::uint32_t pc, std::uint32_t plain) {
    out();
    const std::uint32_t r = ee::ps2_interpret_from(pc, plain, &CPU);
    in();
    return r;
}
#endif

extern "C" std::uint32_t EE_CALL(ps2_syscall)(std::uint32_t pc
#ifdef PS2_EE_ARM
    , std::uint32_t, Cpu *cpu
#endif
) {
#ifndef PS2_EE_ARM
    Cpu *const cpu = &CPU;
    out();
#endif
    if (cpu != &g_cpu) {
        const bool aside = side::is(*cpu), done = !aside && beside::quick_syscall(*cpu);
#ifndef PS2_EE_ARM
        in();
#endif
        return done ? 0 : aside ? side::hand_back(*cpu, pc) : beside::hand_back(*cpu, pc);
    }
    if (kernel::quick_syscall(g_cpu)) {
#ifndef PS2_EE_ARM
        in();
#endif
        return 0;
    }
    g_cpu.pc = pc + 4u;
    ps2::syscall(g_cpu, pc);
#ifndef PS2_EE_ARM
    in();
#endif
#ifdef PS2_EE_STALE
    ps2_stale[4] = ps2_stale[5] = false;
#endif
    if (g_cpu.pc == pc + 4u) return 0;
    g_cpu.pc |= kUnwind;
    return 1;
}
extern "C" std::uint32_t EE_CALL(ps2_stop)(std::uint32_t pc, const char *what
#ifdef PS2_EE_ARM
    , Cpu *cpu
#endif
) {
#ifndef PS2_EE_ARM
    Cpu *const cpu = &CPU;
#endif
    stop(*cpu, pc, what);
    return 1;
}
#ifdef PS2_EE_ARM
extern "C" void ps2_device_beside(std::uint64_t (*function)(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t), std::uint32_t *args, Cpu *cpu) {
    const auto what = [=] {
        const std::uint64_t r = function(args[0], args[1], args[2], args[3]);
        std::memcpy(args, &r, 8);
    };
    side::is(*cpu) ? side::on_the_game(*cpu, what) : beside::on_the_game(what);
}
#define DEVICE(...) __VA_ARGS__
#else
#define DEVICE(...) if (&CPU != &g_cpu) return side::is(CPU) ? side::on_the_game(CPU, [&] { __VA_ARGS__; }) : beside::on_the_game([&] { __VA_ARGS__; }); __VA_ARGS__
#endif
extern "C" std::uint32_t EE_CALL(ps2_dev_ld8)(std::uint32_t a) { std::uint32_t v; [&] { DEVICE(v = slow_ld8(a)); }(); return v; }
extern "C" std::uint32_t EE_CALL(ps2_dev_ld16)(std::uint32_t a) { std::uint32_t v; [&] { DEVICE(v = slow_ld16(a)); }(); return v; }
extern "C" std::uint32_t EE_CALL(ps2_dev_ld32)(std::uint32_t a) { std::uint32_t v; [&] { DEVICE(v = slow_ld32(a)); }(); return v; }
extern "C" std::uint64_t EE_CALL(ps2_dev_ld64)(std::uint32_t a) { std::uint64_t v; [&] { DEVICE(v = slow_ld64(a)); }(); return v; }
extern "C" void EE_CALL(ps2_dev_ld128)(std::uint32_t a, Reg128 *v) { DEVICE(slow_ld128(a & ~15u, *v)); }
extern "C" void EE_CALL(ps2_dev_st8)(std::uint32_t a, std::uint32_t v) { DEVICE(slow_st8(a, static_cast<std::uint8_t>(v))); }
extern "C" void EE_CALL(ps2_dev_st16)(std::uint32_t a, std::uint32_t v) { DEVICE(slow_st16(a, static_cast<std::uint16_t>(v))); }
extern "C" void EE_CALL(ps2_dev_st32)(std::uint32_t a, std::uint32_t v) { DEVICE(slow_st32(a, v)); }
extern "C" void EE_CALL(ps2_dev_st64)(std::uint32_t a, std::uint32_t low, std::uint32_t high) { DEVICE(slow_st64(a, static_cast<std::uint64_t>(high) << 32 | low)); }
extern "C" void EE_CALL(ps2_dev_st128)(std::uint32_t a, const Reg128 *v) { DEVICE(slow_st128(a & ~15u, *v)); }
