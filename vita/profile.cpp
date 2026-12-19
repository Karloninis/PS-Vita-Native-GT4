#include "profile.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <atomic>
#include <cstdio>
#include <cstring>

void register_generated_code();

extern "C" {
int sceKernelSuspendThreadForVM(SceUID thread);
int sceKernelResumeThreadForVM(SceUID thread);
int sceKernelGetThreadContextForVM(SceUID thread, void *cpu, void *vfp);
int _sceKernelGetThreadContextForVM(SceUID thread, void *cpu, void *vfp);
}

extern "C" {
volatile std::uint32_t profile_spins = 0, profile_stop = 0;
int profile_spin(SceSize, void *);
}
__asm__(R"(
    .pushsection .text
    .syntax unified
    .arm
    .align 4
    .global profile_spin
    .type profile_spin, %function
profile_spin:
    push {r4-r10, lr}
    movw r2, #:lower16:profile_spins
    movt r2, #:upper16:profile_spins
    movw r3, #:lower16:profile_stop
    movt r3, #:upper16:profile_stop
    movw r4, #0x0004
    movt r4, #0x51A5
    add r5, r4, #1
    add r6, r4, #2
    add r7, r4, #3
    add r8, r4, #4
    add r9, r4, #5
    add r10, r4, #6
1:  ldr r0, [r2]
    add r0, r0, #1
    str r0, [r2]
    ldr r1, [r3]
    cmp r1, #0
    beq 1b
    mov r0, #0
    pop {r4-r10, pc}
    .size profile_spin, . - profile_spin
    .popsection
)");

namespace profile {

namespace {

constexpr std::uint32_t kMagic = 0x51A50000;
using Get = int (*)(SceUID, void *, void *);
Get g_get = nullptr;
int g_pc_at = -1, g_lr_at = -1;
alignas(64) std::uint32_t g_cpu[256], g_vfp[256];

std::atomic<SceUID> g_threads[3] = {};
std::atomic<std::uint32_t> g_frame{0};
std::atomic<bool> g_run{false};
SceUID g_sampler = -1, g_file = -1;
std::uint32_t g_errors = 0;

std::string probe() {
    const SceUID t = sceKernelCreateThread("spin", profile_spin, 0x10000100, 16 * 1024, 0, 0x10000 << 1, nullptr);
    if (t < 0) return "no thread to try it on";
    sceKernelStartThread(t, 0, nullptr);
    sceKernelDelayThread(3000);
    std::string said;
    const struct { const char *name; Get get; } ways[] = {{"SceLibKernel", sceKernelGetThreadContextForVM}, {"SceThreadmgr", _sceKernelGetThreadContextForVM}};
    for (const auto &w : ways) {
        for (int first = 0; first < 3 && !g_get; ++first) {
            std::memset(g_cpu, 0, sizeof g_cpu);
            std::memset(g_vfp, 0, sizeof g_vfp);
            static const std::uint32_t sizes[] = {0, 0x48, 0x90};
            g_cpu[0] = sizes[first];
            const int a = sceKernelSuspendThreadForVM(t);
            const int b = a < 0 ? -1 : w.get(t, g_cpu, g_vfp);
            const int c = a < 0 ? 0 : sceKernelResumeThreadForVM(t);
            for (int i = 4; b >= 0 && i + 12 < 256; ++i) {
                bool all = true;
                for (int k = 0; k < 7; ++k) all = all && g_cpu[i + k] == kMagic + 4 + static_cast<std::uint32_t>(k);
                if (!all) continue;
                g_get = w.get;
                g_lr_at = i + 10;
                g_pc_at = i + 11;
                break;
            }
            char line[96];
            std::snprintf(line, sizeof line, "%s%s/%d: %08X %08X %08X", said.empty() ? "" : "; ", w.name, first, static_cast<unsigned>(a), static_cast<unsigned>(b), static_cast<unsigned>(c));
            if (!g_get) said += line;
            if (a < 0) break;
        }
    }
    if (g_get) {
        const std::uint32_t at = g_cpu[g_pc_at], from = reinterpret_cast<std::uint32_t>(profile_spin) & ~3u;
        const std::uint32_t before = profile_spins;
        sceKernelDelayThread(3000);
        if (at - from > 256u) said = "a program counter that cannot be", g_get = nullptr;
        else if (profile_spins == before) said = "the thread did not go on", g_get = nullptr;
    }
    profile_stop = 1;
    SceUInt wait = 100000;
    if (sceKernelWaitThreadEnd(t, nullptr, &wait) >= 0) sceKernelDeleteThread(t);
    return g_get ? "" : said;
}

int sampler(SceSize, void *) {
    static std::uint32_t block[16384];
    std::uint32_t n = 0, rounds = 0;
    const auto put = [&](std::uint32_t v) {
        block[n++] = v;
        if (n == sizeof block / 4) {
            sceIoWrite(g_file, block, sizeof block);
            n = 0;
        }
    };
    while (g_run.load(std::memory_order_relaxed)) {
        sceKernelDelayThread(930 + (rounds * 37u) % 140u);
        if (rounds++ % 64 == 0) {
            put(0xFFFFFFFFu);
            put(g_frame.load(std::memory_order_relaxed));
            put(static_cast<std::uint32_t>(sceKernelGetProcessTimeWide() / 1000));
        }
        for (const auto &thread : g_threads) {
            std::uint32_t pc = 0, lr = 0;
            const SceUID t = thread.load(std::memory_order_relaxed);
            if (t && sceKernelSuspendThreadForVM(t) >= 0) {
                if (g_get(t, g_cpu, g_vfp) >= 0) pc = g_cpu[g_pc_at], lr = g_cpu[g_lr_at];
                else ++g_errors;
                if (sceKernelResumeThreadForVM(t) < 0) {
                    for (int k = 0; k < 50 && sceKernelResumeThreadForVM(t) < 0; ++k) sceKernelDelayThread(100);
                    g_run = false;
                }
            }
            put(pc);
            put(lr);
        }
    }
    if (n) sceIoWrite(g_file, block, n * 4);
    sceIoClose(g_file);
    return 0;
}

}

std::string start(const char *path) {
    const std::string why = probe();
    if (!g_get) return "off (" + why + ")";
    g_file = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (g_file < 0) return "off (no file)";
    const std::uint32_t head[4] = {0x50345447u, 1u, reinterpret_cast<std::uint32_t>(&register_generated_code), 0u};
    sceIoWrite(g_file, head, sizeof head);
    g_run = true;
    g_sampler = sceKernelCreateThread("profile", sampler, 0x10000100 - 31, 32 * 1024, 0, 0x70000, nullptr);
    if (g_sampler < 0 || sceKernelStartThread(g_sampler, 0, nullptr) < 0) return "off (no thread)";
    char line[64];
    std::snprintf(line, sizeof line, "on (registers at word %d)", g_pc_at - 15);
    return line;
}

void here(int which) { g_threads[which] = sceKernelGetThreadId(); }
void mark(std::uint64_t frame) { g_frame.store(static_cast<std::uint32_t>(frame), std::memory_order_relaxed); }

void stop() {
    if (!g_run.exchange(false)) return;
    SceUInt wait = 2000000;
    sceKernelWaitThreadEnd(g_sampler, nullptr, &wait);
}

}
