#include "console.hpp"
#include "note.hpp"

#include "ps2/memory.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <taihen.h>
#include <vita2d.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace console {

namespace {

struct MemoryResult {
    const char *name;
    unsigned bytes;
    float read_ns = 0, copy_mb = 0, clib_mb = 0, fill_mb = 0;
};
MemoryResult g_memory[] = {
    {"program data, 16 MB", 16u << 20}, {"program data, 1 MB", 1u << 20}, {"program data, 64 KB", 64u << 10}, {"contiguous, 16 MB", 16u << 20},
    {"video, 4 MB", 4u << 20}, {"video through L1, 4 MB", 4u << 20}, {"uncached, 4 MB", 4u << 20},
};
SceKernelFreeMemorySizeInfo g_free{};
int g_errors[3] = {};
float g_fresh_cached = -1, g_fresh_uncached = -1;

__attribute__((naked, noinline, target("arm"))) void count_cycles(unsigned) {
    __asm__("1:\n\t.rept 256\n\tadd r3, r3, #1\n\t.endr\n\tsubs r0, r0, #1\n\tbne 1b\n\tbx lr");
}

void try_memory(MemoryResult &r, std::uint8_t *p) {
    const unsigned bytes = r.bytes, n = bytes / 64;
    const auto at = [p](unsigned i) -> std::uint32_t & { return *reinterpret_cast<std::uint32_t *>(p + i * 64u); };
    for (unsigned i = 0; i < n; ++i) at(i) = i;
    std::uint32_t random = 2463534242u;
    for (unsigned i = n - 1; i; --i) {
        random ^= random << 13, random ^= random >> 17, random ^= random << 5;
        std::swap(at(i), at(random % i));
    }
    unsigned k = 0;
    for (unsigned i = 0; i < n / 4; ++i) k = at(k);
    double from = now_ms();
    for (int i = 0; i < 100000; ++i) k = at(k);
    __asm__ volatile("" : : "r"(k));
    r.read_ns = static_cast<float>((now_ms() - from) * 1e6 / 100000);
    const unsigned half = bytes / 2, rounds = std::max(1u, (8u << 20) / half);
    const auto speed = [&](auto &&one) {
        const double start = now_ms();
        for (unsigned i = 0; i < rounds; ++i) {
            one();
            __asm__ volatile("" : : : "memory");
        }
        return static_cast<float>(static_cast<double>(rounds) * half / 1048576.0 * 1000.0 / (now_ms() - start));
    };
    r.copy_mb = speed([&] { std::memcpy(p, p + half, half); });
    r.clib_mb = speed([&] { sceClibMemcpy(p, p + half, half); });
    r.fill_mb = speed([&] { sceClibMemset(p, 0, half); });
}

float fresh(SceKernelMemBlockType type) {
    vita2d_texture_set_alloc_memblock_type(type);
    vita2d_texture *t = vita2d_create_empty_texture_format(256, 256, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR);
    vita2d_texture_set_alloc_memblock_type(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW);
    if (!t) return -1;
    unsigned good = 0, seen = 0;
    vita2d_set_vblank_wait(0);
    for (unsigned round = 1; round <= 18; ++round) {
        auto *to = static_cast<std::uint32_t *>(vita2d_texture_get_datap(t));
        const unsigned stride = vita2d_texture_get_stride(t) / 4;
        const auto value = [round](unsigned x, unsigned y) { return 0xFF000000u | ((x * 5 + round * 37) & 255u) | ((y * 3 + round * 91) & 255u) << 8 | ((round * 53 + x + y) & 255u) << 16; };
        for (unsigned y = 0; y < 256; ++y)
            for (unsigned x = 0; x < 256; ++x) to[y * stride + x] = value(x, y);
        vita2d_start_drawing();
        vita2d_clear_screen();
        vita2d_draw_texture(t, 0.0f, 0.0f);
        vita2d_end_drawing();
        vita2d_wait_rendering_done();
        vita2d_swap_buffers();
        const auto *screen = static_cast<const std::uint32_t *>(vita2d_get_current_fb());
        if (round > 8)
            for (unsigned y = 4; y < 256; y += 8)
                for (unsigned x = 4; x < 256; x += 8) {
                    ++seen;
                    const std::uint32_t d = screen[y * 960 + x] ^ value(x, y);
                    good += !(d & 0xF8F8F8u);
                }
    }
    vita2d_wait_rendering_done();
    vita2d_free_texture(t);
    return 100.0f * static_cast<float>(good) / static_cast<float>(seen);
}

}

void fastest_clocks() {
    scePowerSetArmClockFrequency(444);
    if (scePowerSetArmClockFrequency(500) < 0 || scePowerGetArmClockFrequency() < 444) scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
}

float measured_mhz() {
    float best = 0;
    for (int t = 0; t < 8; ++t) {
        const SceUInt64 from = sceKernelGetProcessTimeWide();
        count_cycles(4000);
        const SceUInt64 to = sceKernelGetProcessTimeWide();
        best = std::max(best, 4000.0f * 257.0f / static_cast<float>(to - from));
    }
    return best;
}

void measure_memory() {
    g_free.size = sizeof g_free;
    sceKernelGetFreeMemorySize(&g_free);
    for (int i = 0; i < 3; ++i) try_memory(g_memory[i], ps2::g_ram);
    std::memset(ps2::g_ram, 0, 16u << 20);
    const struct { SceKernelMemBlockType type; int result; } kinds[4] = {
        {SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW, 3}, {SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 4}, {SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_L1WBWA_RW, 5}, {SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 6}};
    for (int i = 0; i < 4; ++i) {
        MemoryResult &r = g_memory[kinds[i].result];
        const SceUID id = sceKernelAllocMemBlock("try", kinds[i].type, r.bytes, nullptr);
        void *p = nullptr;
        if (id < 0) {
            if (i < 3) g_errors[i] = id;
            continue;
        }
        if (sceKernelGetMemBlockBase(id, &p) >= 0) try_memory(r, static_cast<std::uint8_t *>(p));
        sceKernelFreeMemBlock(id);
    }
}

void measure_sharing() {
    g_fresh_uncached = fresh(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE);
    g_fresh_cached = fresh(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW);
    note("gpu sees new data: uncached %.1f%%, cached %.1f%%", static_cast<double>(g_fresh_uncached), static_cast<double>(g_fresh_cached));
}

void report(std::FILE *f) {
    std::fprintf(f, "other clocks: bus %d gpu %d xbar %d\n", scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
    std::fprintf(f, "free memory: user %d cdram %d contiguous %d; model %X\n", g_free.size_user, g_free.size_cdram, g_free.size_phycont, static_cast<unsigned>(sceKernelGetModel()));
    for (const MemoryResult &m : g_memory)
        std::fprintf(f, "memory, %s: %.1f ns a read, copy %.0f MB/s, system copy %.0f MB/s, fill %.0f MB/s\n", m.name, static_cast<double>(m.read_ns), static_cast<double>(m.copy_mb), static_cast<double>(m.clib_mb), static_cast<double>(m.fill_mb));
    std::fprintf(f, "memory errors: %08X %08X %08X\n", static_cast<unsigned>(g_errors[0]), static_cast<unsigned>(g_errors[1]), static_cast<unsigned>(g_errors[2]));
    std::fprintf(f, "gpu sees new data: uncached %.1f%%, cached %.1f%%\n", static_cast<double>(g_fresh_uncached), static_cast<double>(g_fresh_cached));
}

namespace {

constexpr int kFourth = 0x80000;
SceUID g_plugin = -1;

float gets_done(int cores) {
    const SceUID self = sceKernelGetThreadId();
    const int before = sceKernelGetThreadCpuAffinityMask(self);
    const int e = sceKernelChangeThreadCpuAffinityMask(self, cores);
    if (e < 0) return 0;
    sceKernelDelayThread(200);
    const double from = now_ms();
    count_cycles(40000);
    const double took = now_ms() - from;
    sceKernelChangeThreadCpuAffinityMask(self, before > 0 ? before : 0x40000);
    sceKernelDelayThread(200);
    return took > 0 ? static_cast<float>(10240.0 / took) : 0;
}

bool exists(const char *path) {
    const SceUID f = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (f >= 0) sceIoClose(f);
    return f >= 0;
}

bool put_there(const char *from, const char *to) {
    const SceUID in = sceIoOpen(from, SCE_O_RDONLY, 0);
    if (in < 0) return false;
    std::vector<char> data(64 << 10);
    const int size = sceIoRead(in, data.data(), static_cast<SceSize>(data.size()));
    sceIoClose(in);
    const SceUID out = size > 0 ? sceIoOpen(to, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666) : -1;
    if (out < 0) return false;
    const bool good = sceIoWrite(out, data.data(), static_cast<SceSize>(size)) == size;
    sceIoClose(out);
    return good;
}

}

bool emulated() {
    SceKernelSystemSwVersion version{};
    version.size = sizeof version;
    return sceKernelGetSystemSwVersion(&version) < 0 || !version.versionString[0];
}

bool open_fourth_core(const char *folder) {
    SceKernelSystemSwVersion version{};
    version.size = sizeof version;
    if (sceKernelGetSystemSwVersion(&version) < 0 || !version.versionString[0]) return false;
    note("firmware %.27s", version.versionString);
    const std::string plugin = std::string(folder) + "/gt4vita.skprx", trying = std::string(folder) + "/plugin-is-starting.txt";
    float fourth = gets_done(kFourth);
    if (fourth <= 0) {
        if (exists(trying.c_str())) {
            note("fourth core: not used, because the plugin for it did not start properly the last time (without the file plugin-is-starting.txt it is tried again)");
            return false;
        }
        if (!put_there("app0:gt4vita.skprx", plugin.c_str())) {
            note("fourth core: the plugin is missing");
            return false;
        }
        const SceUID mark = sceIoOpen(trying.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (mark >= 0) {
            sceIoWrite(mark, "1", 1);
            sceIoSyncByFd(mark, 0);
            sceIoClose(mark);
        }
        sceIoSync("ux0:", 0);
        g_plugin = taiLoadStartKernelModule(plugin.c_str(), 0, nullptr, 0);
        fourth = gets_done(kFourth);
        if (fourth <= 0) note("fourth core: closed (plugin %08X, core %08X)", static_cast<unsigned>(g_plugin), static_cast<unsigned>(sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), kFourth)));
        sceIoRemove(trying.c_str());
    }
    if (fourth <= 0) return false;
    float least = fourth, most = fourth;
    for (int k = 0; k < 4; ++k) {
        const float now = gets_done(kFourth);
        least = std::min(least, now);
        most = std::max(most, now);
    }
    note("fourth core: open (plugin %08X), %.0f to %.0f MHz of it free; the third: %.0f", static_cast<unsigned>(g_plugin), static_cast<double>(least), static_cast<double>(most), static_cast<double>(gets_done(0x40000)));
    return most > 100;
}

void tidy_up(const char *folder) {
    const std::string at = std::string(folder) + "/";
    std::uint32_t v[20] = {};
    const SceUID f = sceIoOpen((at + "cache.bin").c_str(), SCE_O_RDONLY, 0);
    if (f >= 0) {
        const int got = sceIoRead(f, v, sizeof v);
        sceIoClose(f);
        note("the old cache plugin came as far as %d bytes: %08X %08X %08X %08X %08X %08X %08X %08X", got, v[0], v[1], v[2], v[3], v[4], v[10], v[12], v[13]);
    }
    for (const char *name : {"gt4cache.skprx", "cache-plugin-is-starting.txt", "cache.bin"}) sceIoRemove((at + name).c_str());
}

void close_fourth_core() {
    if (g_plugin > 0) taiStopUnloadKernelModule(g_plugin, 0, nullptr, 0, nullptr, nullptr);
    g_plugin = -1;
}

}
