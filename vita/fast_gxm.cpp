#include "timeline.hpp"
#include "fast_gxm.hpp"
#include "swizzle.hpp"
#include "note.hpp"

#include "gs/fast_shaders.hpp"
#include "gs/models_check.hpp"
#include "gs/queue.hpp"
#include "copy.hpp"
#include "spans.hpp"
#include "vu_kernels.hpp"

#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/power.h>
#include <vita2d.h>
#include <vitashark.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <iterator>
#include <map>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" {
extern SceGxmVertexProgram *_vita2d_colorVertexProgram, *_vita2d_textureVertexProgram;
extern SceGxmFragmentProgram *_vita2d_colorFragmentProgram, *_vita2d_textureFragmentProgram;
}

namespace gxm {

namespace {

using namespace ps2::gs::fast;

class Pool {
public:
    bool start(const char *name, SceKernelMemBlockType type, unsigned bytes, SceGxmMemoryAttribFlags access) {
        const unsigned step = type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW ? 256 * 1024 : 4096;
        bytes = (bytes + step - 1) & ~(step - 1);
        const SceUID id = sceKernelAllocMemBlock(name, type, bytes, nullptr);
        void *p = nullptr;
        if (id < 0 || sceKernelGetMemBlockBase(id, &p) < 0) {
            note("%s: no %u KB of memory (%08X)", name, bytes / 1024, static_cast<unsigned>(id));
            return false;
        }
        const int e = sceGxmMapMemory(p, bytes, access);
        if (e < 0) note("%s: cannot be mapped (%08X)", name, static_cast<unsigned>(e));
        id_ = id;
        base_ = static_cast<std::uint8_t *>(p);
        size_ = bytes;
        free_[0] = bytes;
        return e >= 0;
    }
    void *take(unsigned bytes, unsigned align) {
        bytes = (bytes + 63u) & ~63u;
        for (auto i = free_.begin(); i != free_.end(); ++i) {
            const unsigned at = (i->first + align - 1) & ~(align - 1), end = i->first + i->second;
            if (at + bytes > end) continue;
            const unsigned from = i->first;
            if (at + bytes < end) free_[at + bytes] = end - at - bytes;
            if (at > from) free_[from] = at - from;
            else free_.erase(from);
            used_ += bytes;
            return base_ + at;
        }
        return nullptr;
    }
    void give(void *p, unsigned bytes) {
        bytes = (bytes + 63u) & ~63u;
        used_ -= bytes;
        auto i = free_.emplace(static_cast<unsigned>(static_cast<std::uint8_t *>(p) - base_), bytes).first;
        const auto after = std::next(i);
        if (after != free_.end() && i->first + i->second == after->first) {
            i->second += after->second;
            free_.erase(after);
        }
        if (i != free_.begin()) {
            const auto before = std::prev(i);
            if (before->first + before->second == i->first) {
                before->second += i->second;
                free_.erase(i);
            }
        }
    }
    void stop() {
        sceGxmFinish(vita2d_get_context());
        sceGxmUnmapMemory(base_);
        sceKernelFreeMemBlock(id_);
        free_.clear();
        base_ = nullptr;
        size_ = used_ = 0;
    }
    unsigned used() const { return used_; }
    bool owns(const void *p) const { return static_cast<const std::uint8_t *>(p) >= base_ && static_cast<const std::uint8_t *>(p) < base_ + size_; }

private:
    SceUID id_ = -1;
    std::uint8_t *base_ = nullptr;
    unsigned size_ = 0, used_ = 0;
    std::map<unsigned, unsigned> free_;
};

Pool g_video, g_shared, g_vertices;
Pool g_models;
Pool g_plain_room;

std::string g_folder, g_report;
double g_waited_us = 0;

struct Watch {
    static constexpr unsigned kScenes = 48, kFirst = 32;
    struct Scene {
        unsigned width = 0, height = 0, lines = 0, draws = 0;
        SceUInt64 sent = 0, done = 0;
        volatile unsigned *where = nullptr;
        unsigned value = 0;
    } scenes[kScenes];
    std::atomic<unsigned> sent{0};
    std::atomic<bool> on{false}, over{false}, ready{false}, held{false};
    std::atomic<float> large{0}, small{0}, rest{0};
    std::atomic<std::uint32_t> looks{0};
    volatile unsigned *last_where = nullptr;
    unsigned last_value = 0;
    SceUInt64 last_done = 0;
    SceUID go = -1;
    unsigned serial = 0, since = 0;

    float busy(unsigned k, SceUInt64 &before) const {
        const Scene &c = scenes[k];
        const SceUInt64 from = std::max(before, c.sent), took = c.done > from ? c.done - from : 0;
        before = std::max(before, c.done);
        return static_cast<float>(took) / 1000.0f;
    }
} g_watch;

int watch_gpu(SceSize, void *) {
    Watch &w = g_watch;
    note("GPU watch: thread %08X, its stack from %p down", static_cast<unsigned>(sceKernelGetThreadId()), __builtin_frame_address(0));
    while (true) {
        sceKernelWaitSema(w.go, 1, nullptr);
        const SceUInt64 from = sceKernelGetProcessTimeWide();
        unsigned k = 0;
        while (static_cast<int>(*w.last_where - w.last_value) < 0 && sceKernelGetProcessTimeWide() - from < 200000) sceKernelDelayThread(70);
        w.last_done = sceKernelGetProcessTimeWide();
        while (sceKernelGetProcessTimeWide() - from < 200000) {
            while (k < w.sent.load(std::memory_order_acquire) && *w.scenes[k].where == w.scenes[k].value) w.scenes[k++].done = sceKernelGetProcessTimeWide(), ps2::timeline::mark(ps2::timeline::kGpu, ps2::timeline::kDone);
            if (w.over.load(std::memory_order_acquire) && k == w.sent.load()) break;
            sceKernelDelayThread(70);
        }
        const bool whole = k && k == w.sent.load();
        if (whole) {
            SceUInt64 before = w.last_done;
            float now[3] = {};
            unsigned draws = 0;
            for (unsigned i = 0; i < k; ++i) {
                const float ms = w.busy(i, before);
                const Watch::Scene &s = w.scenes[i];
                draws += s.draws;
                if (s.width > 256 && s.height > 400) now[0] += ms / Work::share(static_cast<float>(s.lines) / static_cast<float>(s.height));
                else now[s.width <= 256 ? 1 : 2] += ms;
            }
            static unsigned without = 0;
            without = now[0] > 0 || w.large.load() <= 0 ? 0 : without + 1;
            if (draws && (!without || without > 3)) {
                std::atomic<float> *const what[3] = {&w.large, &w.small, &w.rest};
                const bool alike = w.looks.load() && (now[0] > 0) == (w.large.load() > 0);
                for (int i = 0; i < 3; ++i) {
                    const float was = what[i]->load();
                    what[i]->store(alike ? was + (now[i] - was) * (i == 1 ? 0.2f : 0.35f) : now[i]);
                }
                w.looks.fetch_add(1);
            }
        }
        w.ready.store(whole);
        w.on.store(false);
    }
    return 0;
}
std::uint32_t g_made = 0;
std::atomic<bool> g_tells{false};
bool g_compiler = false, g_no_compiler = false;

void on_message(const char *text, shark_log_level level, int line) {
    note("shader %s line %d: %s", level == SHARK_LOG_ERROR ? "error" : level == SHARK_LOG_WARNING ? "warning" : "note", line, text);
    if (level == SHARK_LOG_ERROR && g_report.size() < 300) g_report += std::string(text) + "  ";
}

std::vector<std::uint8_t> read_file(const std::string &path) {
    std::vector<std::uint8_t> data;
    const SceUID f = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (f < 0) return data;
    const SceOff size = sceIoLseek(f, 0, SCE_SEEK_END);
    sceIoLseek(f, 0, SCE_SEEK_SET);
    if (size > 0 && size < 1 << 20) {
        data.resize(static_cast<std::size_t>(size));
        if (sceIoRead(f, data.data(), static_cast<SceSize>(size)) != size) data.clear();
    }
    sceIoClose(f);
    return data;
}

void write_file(const std::string &path, const void *data, std::size_t bytes, int how) {
    const SceUID f = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | how, 0666);
    if (f < 0) return;
    sceIoWrite(f, data, static_cast<SceSize>(bytes));
    sceIoClose(f);
}

const SceGxmProgram *compile(const std::string &source, shark_type type) {
    std::uint32_t h = 2166136261u;
    for (const char c : source) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
    char name[32];
    std::snprintf(name, sizeof name, "/%08x.gxp", static_cast<unsigned>(h));
    const auto keep = [](const void *data, std::size_t size) -> const SceGxmProgram * {
        void *p = memalign(16, size);
        if (p) std::memcpy(p, data, size);
        return static_cast<const SceGxmProgram *>(p);
    };
    const std::vector<std::uint8_t> there = read_file(g_folder + name);
    if (!there.empty()) {
        const SceGxmProgram *p = keep(there.data(), there.size());
        if (p && sceGxmProgramCheck(p) >= 0) return p;
    }
    if (g_no_compiler) return nullptr;
    if (!g_compiler) {
        if (shark_init("ur0:data/libshacccg.suprx") < 0 && shark_init("ur0:data/external/libshacccg.suprx") < 0) {
            g_no_compiler = true;
            g_report = "libshacccg.suprx not found";
            return nullptr;
        }
        shark_install_log_cb(on_message);
        shark_set_warnings_level(SHARK_WARN_HIGH);
        g_compiler = true;
    }
    std::uint32_t size = static_cast<std::uint32_t>(source.size());
    const SceGxmProgram *made = shark_compile_shader_extended(source.c_str(), &size, type, SHARK_OPT_UNSAFE, SHARK_ENABLE, SHARK_DISABLE, SHARK_ENABLE);
    const SceGxmProgram *p = nullptr;
    if (made) {
        p = keep(made, size);
        write_file(g_folder + name, made, size, SCE_O_TRUNC);
        ++g_made;
    }
    shark_clear_output();
    return p;
}

SceGxmShaderPatcher *g_patcher = nullptr;

bool start_patcher() {
    constexpr unsigned kBuffer = 512 * 1024, kVertexCode = 64 * 1024, kFragmentCode = 512 * 1024;
    const auto block = [](unsigned bytes) -> void * {
        const SceUID id = sceKernelAllocMemBlock("gs_programs", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, bytes, nullptr);
        void *p = nullptr;
        return id >= 0 && sceKernelGetMemBlockBase(id, &p) >= 0 ? p : nullptr;
    };
    void *const buffer = block(kBuffer), *const vertex = block(kVertexCode), *const fragment = block(kFragmentCode);
    SceGxmShaderPatcherParams p{};
    if (!buffer || !vertex || !fragment || sceGxmMapMemory(buffer, kBuffer, SCE_GXM_MEMORY_ATTRIB_RW) < 0 || sceGxmMapVertexUsseMemory(vertex, kVertexCode, &p.vertexUsseOffset) < 0 ||
        sceGxmMapFragmentUsseMemory(fragment, kFragmentCode, &p.fragmentUsseOffset) < 0)
        return false;
    p.hostAllocCallback = [](void *, SceSize size) -> void * { return std::malloc(size); };
    p.hostFreeCallback = [](void *, void *mem) { std::free(mem); };
    p.bufferMem = buffer;
    p.bufferMemSize = kBuffer;
    p.vertexUsseMem = vertex;
    p.vertexUsseMemSize = kVertexCode;
    p.fragmentUsseMem = fragment;
    p.fragmentUsseMemSize = kFragmentCode;
    const int e = sceGxmShaderPatcherCreate(&p, &g_patcher);
    if (e < 0) note("shader patcher: %08X", static_cast<unsigned>(e));
    return e >= 0;
}

unsigned learn(const SceGxmProgram *source, const SceGxmProgramParameter *const *parts, const unsigned *counts, unsigned n, unsigned *at) {
    alignas(16) static float buffer[256];
    const unsigned bytes = sceGxmProgramGetDefaultUniformBufferSize(source);
    if (!bytes || bytes > sizeof buffer) return 0;
    for (unsigned k = 0; k < n; ++k) {
        at[k] = ~0u;
        if (!parts[k]) continue;
        at[k] = sceGxmProgramParameterGetResourceIndex(parts[k]);
        if ((at[k] + counts[k]) * 4 > bytes || counts[k] > 64) return 0;
        float numbers[64];
        for (unsigned i = 0; i < counts[k]; ++i) numbers[i] = static_cast<float>(k * 100 + i + 1);
        std::memset(buffer, 0, sizeof buffer);
        sceGxmSetUniformDataF(buffer, parts[k], 0, counts[k], numbers);
        if (std::memcmp(buffer + at[k], numbers, counts[k] * 4)) return 0;
    }
    return bytes;
}

struct Program {
    SceGxmFragmentProgram *program = nullptr;
    const SceGxmProgramParameter *limits = nullptr, *test = nullptr, *fog = nullptr, *window = nullptr, *bits = nullptr, *places = nullptr;
    unsigned at[6] = {}, bytes = 0;
    bool uniforms = false, good = false;
    const SceGxmProgram *source = nullptr;
    std::uint32_t draws = 0;
};

struct Flat {
    SceGxmVertexProgram *program = nullptr;
    const SceGxmProgram *source = nullptr;
    const SceGxmProgramParameter *scale = nullptr, *offset = nullptr, *map = nullptr, *mistiness = nullptr, *how = nullptr;
    unsigned at[5] = {}, bytes = 0;
} g_flat[2];
SceGxmVertexProgram *g_plain_color = nullptr, *g_plain_texture = nullptr;
bool g_plain = false;
Reading g_reading = Reading::Value;
bool g_reading_known = false;
std::unordered_map<std::uint64_t, Program> g_programs;

struct Wanted { const char *name; unsigned offset; SceGxmAttributeFormat format; unsigned count, skip; };

SceGxmVertexProgram *make_vertex(const SceGxmProgram *source, const Wanted *wanted, unsigned count, unsigned stride = sizeof(GpuVertex)) {
    SceGxmShaderPatcher *const patcher = g_patcher;
    SceGxmShaderPatcherId id;
    if (sceGxmShaderPatcherRegisterProgram(patcher, source, &id) < 0) return nullptr;
    SceGxmVertexAttribute a[6]{};
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i) {
        const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(source, wanted[i].name);
        if (!p) continue;
        a[n].offset = static_cast<unsigned short>(wanted[i].offset);
        a[n].format = static_cast<unsigned char>(wanted[i].format);
        a[n].componentCount = static_cast<unsigned char>(wanted[i].count);
        a[n++].regIndex = static_cast<unsigned short>(sceGxmProgramParameterGetResourceIndex(p) + wanted[i].skip);
    }
    SceGxmVertexStream stream{};
    stream.stride = static_cast<unsigned short>(stride);
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    SceGxmVertexProgram *made = nullptr;
    const int e = sceGxmShaderPatcherCreateVertexProgram(patcher, id, a, n, &stream, 1, &made);
    if (e < 0) note("vertex program: %08X", static_cast<unsigned>(e));
    return e < 0 ? nullptr : made;
}

constexpr unsigned kParts = 14;
struct LookProgram {
    const SceGxmProgram *source = nullptr;
    SceGxmVertexProgram *forms[4] = {};
    const SceGxmProgramParameter *parts[kParts] = {};
    unsigned at[kParts] = {}, bytes = 0;
    bool good = false;
} g_looks[2][kLooks];
const char *const kPartNames[kParts] = {"scale", "offset", "map", "across", "down", "ahead", "from", "size", "base", "fine", "power", "mistiness", "how", "light"};
SceGxmVertexProgram *g_plain_model_color = nullptr, *g_plain_model_texture = nullptr;

void make_looks(bool quick) {
    static const SceGxmAttributeFormat kinds[4] = {SCE_GXM_ATTRIBUTE_FORMAT_F32, SCE_GXM_ATTRIBUTE_FORMAT_S16, SCE_GXM_ATTRIBUTE_FORMAT_S8, SCE_GXM_ATTRIBUTE_FORMAT_U8N};
    for (int l = 0; l < static_cast<int>(kLooks); ++l) {
        LookProgram &p = g_looks[quick][l];
        const Look look = static_cast<Look>(l);
        p.source = compile(model_text(Language::Cg, look, quick), SHARK_VERTEX_SHADER);
        if (!p.source) continue;
        p.good = true;
        const bool pair = look == Look::Morph;
        for (const Form form : {pair ? Form::Pair : Form::Small, pair ? Form::Pair : look == Look::Paint ? Form::Large : Form::Normal}) {
            if (p.forms[static_cast<int>(form)]) continue;
            const Place where[4] = {spot_of(form), paint_of(form), st_of(form), normal_of(form, look)};
            static const char *const names[4] = {"spot", "paint", "st", "normal"}, *const both[6] = {"spot1", "paint", "st", "spot2", "paint2", "st2"};
            Wanted wanted[6];
            const unsigned parts = pair ? 6 : 4;
            for (unsigned k = 0; k < parts; ++k) {
                const Place &at = where[pair ? k % 3 : k];
                wanted[k] = {pair ? both[k] : names[k], at.offset + (k >= 3 && pair ? kFormBytes[3] / 2 : 0u), kinds[at.kind], at.count, 0};
            }
            p.good &= (p.forms[static_cast<int>(form)] = make_vertex(p.source, wanted, parts, kFormBytes[static_cast<int>(form)])) != nullptr;
        }
        unsigned counts[kParts];
        for (unsigned k = 0; k < kParts; ++k) {
            p.parts[k] = sceGxmProgramFindParameterByName(p.source, kPartNames[k]);
            counts[k] = k == kParts - 1 ? kLights[l] * 4 : 4;
        }
        p.bytes = learn(p.source, p.parts, counts, kParts, p.at);
        note("model program %d%s: %s, %u bytes of numbers%s", l, quick ? " (quick)" : "", p.good ? "good" : "no", static_cast<unsigned>(sceGxmProgramGetDefaultUniformBufferSize(p.source)), p.bytes ? "" : ", one by one");
    }
}

SceGxmBlendInfo blending(PixelKey k, bool unit) {
    SceGxmBlendInfo b{};
    b.colorMask = static_cast<unsigned char>((k.write_rgb ? SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_G | SCE_GXM_COLOR_MASK_B : 0) | (k.write_a ? SCE_GXM_COLOR_MASK_A : 0));
    b.colorFunc = b.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
    b.colorSrc = b.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
    b.colorDst = b.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
    if (!unit || !k.blend) return b;
    if (k.shine()) {
        b.colorFunc = b.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
        b.colorSrc = SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, b.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
        return b;
    }
    if (k.strong()) {
        b.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
        b.colorSrc = b.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
        return b;
    }
    if (!k.unit) b.colorMask &= static_cast<unsigned char>(~SCE_GXM_COLOR_MASK_A);
    const bool target = k.c == 1;
    const SceGxmBlendFactor factor = target ? SCE_GXM_BLEND_FACTOR_DST_ALPHA : SCE_GXM_BLEND_FACTOR_SRC_ALPHA, rest = target ? SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    b.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
    if (k.a == 0 && k.b == 1 && k.d == 1) b.colorSrc = factor, b.colorDst = rest;
    else if (k.a == 1 && k.b == 0 && k.d == 0) b.colorSrc = rest, b.colorDst = factor;
    else if (k.a == 0 && k.b == 2 && k.d == 1) b.colorSrc = factor, b.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
    else if (k.a == 1 && k.b == 2 && k.d == 2) b.colorSrc = SCE_GXM_BLEND_FACTOR_ZERO, b.colorDst = factor;
    else if (k.a == 2 && k.b == 0 && k.d == 1) b.colorFunc = SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT, b.colorSrc = factor, b.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
    else if (k.a == 0 && k.b == 2 && k.d == 2) b.colorSrc = factor, b.colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
    else if (k.a == 1 && k.b == 2 && k.d == 0) b.colorSrc = SCE_GXM_BLEND_FACTOR_ONE, b.colorDst = factor;
    else b.colorSrc = factor, b.colorDst = rest;
    return b;
}

bool make_fragment(const SceGxmProgram *source, const SceGxmBlendInfo *blend, const SceGxmProgram *vertex, SceGxmFragmentProgram **to) {
    SceGxmShaderPatcher *const patcher = g_patcher;
    SceGxmShaderPatcherId id;
    int e = sceGxmShaderPatcherRegisterProgram(patcher, source, &id);
    if (e >= 0) e = sceGxmShaderPatcherCreateFragmentProgram(patcher, id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, blend, vertex, to);
    if (e < 0) note("fragment program: %08X", static_cast<unsigned>(e));
    return e >= 0;
}

struct Head {
    std::uint32_t magic;
    std::uint8_t version[4];
    std::uint32_t size, binary, source, flags, buffers, units[2], parameters, parameters_at, varyings_at;
    std::uint16_t inputs, constants;
    std::uint32_t rooms;
    std::uint16_t blend_rooms, phases;
    std::uint32_t count, at, count_before, at_before;
};

void remember(std::uint64_t which) {
    static std::vector<std::uint64_t> known;
    static bool read = false;
    const std::string path = g_folder + "/needed3.bin";
    if (!read) {
        read = true;
        const std::vector<std::uint8_t> data = read_file(path);
        known.resize(data.size() / 8);
        std::memcpy(known.data(), data.data(), known.size() * 8);
    }
    if (std::find(known.begin(), known.end(), which) != known.end()) return;
    known.push_back(which);
    write_file(path, &which, 8, SCE_O_APPEND);
}

Program &program_for(PixelKey k, const Quick &quick);
Program &program(PixelKey k, const Quick &quick) {
    struct Known {
        std::uint64_t key = ~0ull;
        Program *program = nullptr;
    };
    static Known known[256];
    const std::uint32_t more = quick.bits();
    const std::uint64_t key = static_cast<std::uint64_t>(more) << 32 | k.bits;
    Known &one = known[((k.bits ^ more << 7) * 0x9E3779B1u) >> 24];
    if (one.key != key) one.program = &program_for(k, quick), one.key = key;
    return *one.program;
}
Program &program_for(PixelKey k, const Quick &quick) {
    auto [it, fresh] = g_programs.try_emplace(static_cast<std::uint64_t>(quick.bits()) << 32 | k.bits);
    Program &p = it->second;
    if (!fresh) return p;
    if (g_plain) {
        const SceGxmProgram *vertex = sceGxmVertexProgramGetProgram(k.texture ? _vita2d_textureVertexProgram : _vita2d_colorVertexProgram);
        const SceGxmBlendInfo b = blending(k, true);
        p.good = (!k.tone || k.special) && make_fragment(sceGxmFragmentProgramGetProgram(k.texture ? _vita2d_textureFragmentProgram : _vita2d_colorFragmentProgram), &b, vertex, &p.program);
        return p;
    }
    const SceGxmProgram *source = nullptr;
    Reading used = g_reading;
    if (k.reads_target() && !g_reading_known) {
        for (const Reading r : {Reading::Value, Reading::Parameter}) {
            source = compile(cg_pixel_text(program_of(k, r), r, quick), SHARK_FRAGMENT_SHADER);
            used = r;
            if (source) break;
        }
        if (!source) used = Reading::Unit;
        g_reading = used;
        g_reading_known = true;
        note("pixels on the screen are read: %s", used == Reading::Value ? "yes, first form" : used == Reading::Parameter ? "yes, second form" : "no, the blending unit does what it can");
    }
    if (k.tone && !k.special && used == Reading::Unit) return p;
    if (quick.on && k.reads_target() && used == Reading::Unit) return p;
    if (!source) source = compile(cg_pixel_text(program_of(k, used), used, quick), SHARK_FRAGMENT_SHADER);
    if (quick.on && !source) return p;
    if (!source && k.reads_target() && used != Reading::Unit) {
        used = Reading::Unit;
        source = compile(cg_pixel_text(program_of(k, used), used), SHARK_FRAGMENT_SHADER);
    }
    if (!source) return p;
    const bool native = k.reads_target() && used != Reading::Unit;
    const SceGxmBlendInfo b = blending(k, !native);
    p.good = make_fragment(source, native ? nullptr : &b, g_flat[quick.on].source, &p.program);
    p.limits = sceGxmProgramFindParameterByName(source, "limits");
    p.test = sceGxmProgramFindParameterByName(source, "test");
    p.fog = sceGxmProgramFindParameterByName(source, "fog");
    p.window = sceGxmProgramFindParameterByName(source, "window");
    p.bits = sceGxmProgramFindParameterByName(source, "bits");
    p.places = sceGxmProgramFindParameterByName(source, "places");
    p.uniforms = p.limits || p.test || p.fog || p.window || p.bits || p.places;
    if (p.uniforms) {
        const SceGxmProgramParameter *const parts[6] = {p.limits, p.test, p.fog, p.window, p.bits, p.places};
        const unsigned counts[6] = {4, 4, 4, 4, 4, 4 * k.places()};
        p.bytes = learn(source, parts, counts, 6, p.at);
    }
    if (p.good) remember(it->first);
    p.source = source;
    return p;
}

constexpr std::uint32_t kFrames = 4, kVertices = 65536, kIndices = 163840;
constexpr std::uint32_t kStripVertices = 131072, kStripIndices = 524288;
constexpr std::uint32_t kModelBytes = 16u << 20;
constexpr std::uint32_t kNumbers = 512 * 1024;
constexpr std::uint32_t kPlainVertices = 196608, kPlainIndices = 393216;

struct Image {
    SceGxmTexture texture{};
    SceGxmTexture ready{};
    const std::uint32_t *colors = nullptr;
    std::uint32_t ways = ~0u;
    int room = -1;
    unsigned row = 0;
    SceGxmColorSurface color{};
    SceGxmDepthStencilSurface depth{};
    void *canvas = nullptr;
    void *data = nullptr;
    unsigned bytes = 0, width = 0, height = 0, lines = 0;
    unsigned sizes = 1;
    bool is_target = false, is_depth = false, video = true;
};

class Images {
public:
    Image &operator[](Handle h) { return parts_[h / kEach][h % kEach]; }
    const Image &operator[](Handle h) const { return parts_[h / kEach][h % kEach]; }
    Handle add(const Image &m) {
        if (size_ / kEach == std::size(parts_)) return 0;
        if (!parts_[size_ / kEach]) parts_[size_ / kEach] = std::make_unique<Image[]>(kEach);
        (*this)[size_] = m;
        return size_++;
    }
    Handle size() const { return size_; }

private:
    static constexpr Handle kEach = 256;
    std::unique_ptr<Image[]> parts_[64];
    Handle size_ = 0;
};

struct Gone {
    Handle handle;
    std::uint32_t *palette;
    unsigned colors;
    std::uint32_t frame;
};

class Gxm : public Backend {
public:
    void bind(Handle color, Handle depth, unsigned how) override {
        if (!split_) return run_bind(color, depth, how);
        Order o;
        o.kind = Order::kBind, o.a = color, o.b = depth, o.c = how;
        page().orders.push_back(o);
    }
    void together(std::uint32_t room, std::uint32_t row, std::uint32_t rows, bool deep) override {
        if (!split_) return run_together(room, row, rows, deep);
        Order o;
        o.kind = Order::kTogether, o.a = room, o.b = row | rows << 16, o.c = deep;
        page().orders.push_back(o);
    }
    Handle part(std::uint32_t room, std::uint32_t row, std::uint32_t w, std::uint32_t h) override {
        std::uint32_t *&memory = rooms_[room];
        if (!memory) {
            if (!(memory = static_cast<std::uint32_t *>(g_video.take(kRoomWidth * kRoomRows * 4, 4096)))) return 0;
            std::memset(memory, 0, kRoomWidth * kRoomRows * 4);
        }
        std::vector<Handle> &mine = parts_[writing_turn_];
        if (parts_used_ == mine.size()) mine.push_back(keep(Image{}));
        const Handle n = mine[parts_used_++];
        Image m;
        m.room = static_cast<int>(room), m.row = row;
        m.width = w, m.height = m.lines = h;
        m.is_target = true;
        m.data = memory + row * kRoomWidth;
        int e = sceGxmColorSurfaceInit(&m.color, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, kRoomWidth, m.data);
        if (e >= 0) e = w == kRoomWidth ? sceGxmTextureInitLinear(&m.texture, m.data, SCE_GXM_TEXTURE_FORMAT_A8B8G8R8, w, h, 0) : sceGxmTextureInitLinearStrided(&m.texture, m.data, SCE_GXM_TEXTURE_FORMAT_A8B8G8R8, w, h, kRoomWidth * 4);
        static bool said = false;
        if (e < 0 && !std::exchange(said, true)) note("part %ux%u: %08X", w, h, static_cast<unsigned>(e));
        images_[n] = m;
        return n;
    }
    void draw(const Draw &d) override {
        if (std::max(d.texture, d.other) >= images_.size()) {
            static unsigned said = 0;
            if (said++ < 20) note("a draw with a texture that does not exist: %08X %08X, %08X", static_cast<unsigned>(d.texture), static_cast<unsigned>(d.other), static_cast<unsigned>(d.pixel.bits));
            return;
        }
        if (d.texture) last_used_[d.texture] = writing_frame_;
        borrows_ |= d.before;
        if (!split_) return run_draw(d), void(before_ = nullptr);
        Batch &b = page();
        if (b.orders.empty() || b.orders.back().kind != Order::kDraw) {
            Order o;
            o.kind = Order::kDraw, o.a = static_cast<std::uint32_t>(b.draws.size()), o.b = 0;
            b.orders.push_back(o);
        }
        ++b.orders.back().b;
        b.draws.push_back(d);
        if (d.view) {
            if (b.view_of != d.view || b.view_serial != d.view_serial || !b.views_used) {
                if (b.views_used == b.views.size()) b.views.push_back(std::make_unique<View>());
                std::memcpy(static_cast<void *>(b.views[b.views_used++].get()), d.view, d.view->bytes());
                b.view_of = d.view, b.view_serial = d.view_serial;
            }
            b.draws.back().view = b.views[b.views_used - 1].get();
        }
    }
    void draw_all(const Draw *d, std::uint32_t count) override {
        if (!split_) return Backend::draw_all(d, count);
        Order o;
        o.kind = Order::kMany, o.many = d, o.a = count;
        page().orders.push_back(o);
        const Handle all = images_.size();
        for (std::uint32_t k = 0; k < count; ++k) {
            if (!d[k].indices) continue;
            if (d[k].texture < all) last_used_[d[k].texture] = writing_frame_;
            borrows_ |= d[k].before;
        }
    }
    bool told(std::uint32_t picture) override { return !split_ || static_cast<std::int32_t>(executed_.load(std::memory_order_acquire) - picture) >= 0; }
    void tone(const std::uint32_t *rgb) override {
        if (!split_) return run_tone(rgb);
        Batch &b = page();
        Order o;
        o.kind = Order::kTone, o.a = static_cast<std::uint32_t>(b.tones.size());
        b.tones.emplace_back();
        std::memcpy(b.tones.back().data(), rgb, 1024);
        b.orders.push_back(o);
    }
    void present(Handle target, float x, float y, float w, float h) override {
        if (!split_) return run_present(target, x, y, w, h);
        Order o;
        o.kind = Order::kPresent, o.a = target, o.at[0] = x, o.at[1] = y, o.at[2] = w, o.at[3] = h;
        page().orders.push_back(o);
    }
    std::uint32_t next_frame() override {
        if (split_) {
            Order o;
            o.kind = Order::kFrame, o.a = borrows_;
            page().orders.push_back(o);
            hand_over();
            while (writing_serial_ + 1 > executed_.load(std::memory_order_acquire) + 1 + kAhead) wait_for_other();
        } else run_frame(borrows_);
        Slot &mine = slots_[writing_turn_];
        parts_used_ = 0;
        mine.value = ++writing_serial_;
        mine.sent = true;
        if (std::exchange(borrows_, false)) {
            Slot &lender = slots_[(writing_turn_ + kFrames - 1) % kFrames];
            lender.other = static_cast<int>(writing_turn_), lender.other_value = mine.value;
        }
        ++writing_frame_;
        writing_turn_ = (writing_turn_ + 1) % kFrames;
        Slot &next = slots_[writing_turn_];
        if (next.sent) {
            const SceUInt64 from = sceKernelGetProcessTimeWide();
            PS2_SPAN(g_drawing, kGpu);
            std::atomic<bool> &at_work = ps2::gs::queue::g_at_work[static_cast<int>(ps2::gs::queue::Role::Render)];
            at_work.store(false, std::memory_order_relaxed);
            SceGxmNotification n = frames_[writing_turn_].done;
            n.value = next.value;
            sceGxmNotificationWait(&n);
            if (next.other >= 0) {
                n = frames_[next.other].done;
                n.value = next.other_value;
                sceGxmNotificationWait(&n);
            }
            at_work.store(true, std::memory_order_relaxed);
            const SceUInt64 took = sceKernelGetProcessTimeWide() - from;
            g_waited_us += static_cast<double>(took);
            ps2::gs::queue::add_waited(ps2::gs::queue::Role::Render, took);
        }
        next.sent = false;
        next.other = -1;
        frames_[writing_turn_].vertex_count = frames_[writing_turn_].index_count = 0;
        std::size_t kept = 0;
        for (const Gone &g : gone_) {
            if (g.frame + kFrames + 1 > writing_frame_) {
                gone_[kept++] = g;
                continue;
            }
            if (g.palette) (g_shared.owns(g.palette) ? g_shared : g_video).give(g.palette, g.colors * 4);
            if (g.handle) release(g.handle);
        }
        gone_.resize(kept);
        return writing_serial_;
    }
    void show(const Tag &tag) {
        if (!split_) return;
        Order o;
        o.kind = Order::kShow;
        page().orders.push_back(o);
        page().tag = tag;
        hand_over();
    }
    void write(Handle target, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h, const std::uint32_t *rgba) override {
        finish_all();
        Image &m = images_[target];
        if (m.lines != m.height) {
            h = std::min(h, m.height - std::min(y, m.height));
            for (std::uint32_t line = y * m.lines / m.height; line < (y + h) * m.lines / m.height; ++line) std::memcpy(static_cast<std::uint32_t *>(m.data) + line * m.width + x, rgba + (std::clamp(line * m.height / m.lines, y, y + h - 1) - y) * w, w * 4);
            return;
        }
        const unsigned across = m.room < 0 ? m.width : kRoomWidth;
        for (std::uint32_t r = 0; r < h && y + r < m.height; ++r) std::memcpy(static_cast<std::uint32_t *>(m.data) + (y + r) * across + x, rgba + r * w, w * 4);
    }
    void read(Handle target, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h, std::uint32_t *rgba, bool wait) override {
        if (wait) finish_all();
        const Image &m = images_[target];
        const unsigned across = m.room < 0 ? m.width : kRoomWidth;
        for (std::uint32_t r = 0; r < h && y + r < m.height; ++r) std::memcpy(rgba + r * w, static_cast<const std::uint32_t *>(m.data) + (m.lines == m.height ? y + r : (y + r) * m.lines / m.height) * across + x, w * 4);
    }
    void split() {
        there_ = sceKernelCreateSema("gs_orders", 0, 0, kBatches, nullptr);
        back_ = sceKernelCreateSema("gs_done", 0, 0, 1, nullptr);
        executed_.store(writing_serial_);
        split_ = there_ >= 0 && back_ >= 0;
    }
    bool is_split() const { return split_; }
    bool quick() const { return quick_; }
    bool holds() const { return hold_; }
    ps2::spans::Track &hands() const { return split_ ? ps2::spans::g_hands : ps2::spans::g_drawing; }

    bool execute(SceUInt timeout_us, Tag &tag) {
        while (done_.load(std::memory_order_relaxed) == written_.load(std::memory_order_acquire)) {
            SceUInt left = timeout_us;
            ps2::timeline::mark(ps2::timeline::kHands, ps2::timeline::kWaits);
            const bool none = sceKernelWaitSema(there_, 1, &left) < 0;
            ps2::timeline::mark(ps2::timeline::kHands, ps2::timeline::kWorks);
            if (none) return false;
        }
        Batch &b = batches_[done_.load(std::memory_order_relaxed) % kBatches];
        bool shows = false;
        for (const Order &o : b.orders) {
            before_ = nullptr;
            switch (o.kind) {
            case Order::kBind: run_bind(o.a, o.b, o.c); break;
            case Order::kTogether: run_together(o.a, o.b & 0xFFFFu, o.b >> 16, o.c); break;
            case Order::kDraw:
                for (std::uint32_t k = 0; k < o.b; ++k) run_draw(b.draws[o.a + k]);
                break;
            case Order::kMany:
                for (std::uint32_t k = 0; k < o.a; ++k) {
                    if (!o.many[k].indices) continue;
                    if (k + 2 < o.a) {
                        const char *const later = reinterpret_cast<const char *>(o.many + k + 2);
                        __builtin_prefetch(later), __builtin_prefetch(later + 32), __builtin_prefetch(later + 64), __builtin_prefetch(later + 96), __builtin_prefetch(later + 128);
                        const Draw &next = o.many[k + 1];
                        if (next.indices && next.texture < images_.size()) __builtin_prefetch(&images_[next.texture]), __builtin_prefetch(reinterpret_cast<const char *>(&images_[next.texture]) + 32);
                        if (next.indices && next.view && next.view != o.many[k].view)
                            for (unsigned at = 0; at < 160; at += 32) __builtin_prefetch(reinterpret_cast<const char *>(next.view) + at);
                    }
                    if (std::max(o.many[k].texture, o.many[k].other) < images_.size()) run_draw(o.many[k]);
                }
                break;
            case Order::kTone: run_tone(b.tones[o.a].data()); break;
            case Order::kPresent: run_present(o.a, o.at[0], o.at[1], o.at[2], o.at[3]); break;
            case Order::kFrame:
                run_frame(o.a);
                executed_.fetch_add(1, std::memory_order_release);
                PS2_SPAN_NEXT(g_hands, 31);
                break;
            case Order::kFinish: finish(); break;
            case Order::kShow: shows = true, tag = b.tag, ps2::timeline::mark(ps2::timeline::kHands, ps2::timeline::kPresent); break;
            }
        }
        b.orders.clear(), b.draws.clear(), b.tones.clear();
        b.views_used = 0;
        before_ = nullptr;
        done_.fetch_add(1, std::memory_order_release);
        if (wanted_.exchange(0)) sceKernelSignalSema(back_, 1);
        return shows;
    }

    bool start() {
        context_ = vita2d_get_context();
        if (!g_video.start("gs_video", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 72u << 20, SCE_GXM_MEMORY_ATTRIB_RW)) return false;
        if (!g_shared.start("gs_shared", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 5u << 20, SCE_GXM_MEMORY_ATTRIB_RW)) return false;
        if (!buffers(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW)) return false;
        volatile unsigned *const region = sceGxmGetNotificationRegion();
        for (std::uint32_t i = 0; i < kFrames; ++i) {
            frames_[i].done.address = region + 16 + i;
            *frames_[i].done.address = 0;
        }
        if (!start_patcher()) return false;
        images_.add(Image{});
        tone_data_ = static_cast<std::uint32_t *>(g_shared.take(256 * 4 * kFrames, 64));

        for (const bool quick : {false, true}) {
            Flat &f = g_flat[quick];
            if (!(f.source = compile(vertex_text(Language::Cg, quick), SHARK_VERTEX_SHADER))) break;
            static const Wanted wanted[5] = {{"corner", 0, SCE_GXM_ATTRIBUTE_FORMAT_U16, 2, 0}, {"depth", 4, SCE_GXM_ATTRIBUTE_FORMAT_F32, 1, 0}, {"paint", 8, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0}, {"st", 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0}, {"haze", 24, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 1, 0}};
            f.program = make_vertex(f.source, wanted, 5);
            f.scale = sceGxmProgramFindParameterByName(f.source, "scale");
            f.offset = sceGxmProgramFindParameterByName(f.source, "offset");
            f.map = sceGxmProgramFindParameterByName(f.source, "map");
            f.mistiness = sceGxmProgramFindParameterByName(f.source, "mistiness");
            f.how = sceGxmProgramFindParameterByName(f.source, "how");
            const SceGxmProgramParameter *const parts[5] = {f.scale, f.offset, f.map, f.mistiness, f.how};
            static const unsigned counts[5] = {4, 4, 4, 4, 4};
            f.bytes = learn(f.source, parts, counts, 5, f.at);
        }
        g_plain = !g_flat[0].program || !g_flat[0].scale || !g_flat[0].offset || !g_flat[0].map;
        quick_ = !g_plain && g_flat[1].program && g_flat[1].scale && g_flat[1].offset && g_flat[1].map && g_flat[1].mistiness && g_flat[1].how;
        if (!g_plain) note("the quick way for pixels: %s", quick_ ? "yes" : "no");
        if (g_plain) {
            note("no shader compiler: simple stand-ins are used");
            static const Wanted flat[3] = {{"aPosition", 0, SCE_GXM_ATTRIBUTE_FORMAT_U16, 2, 0}, {"aPosition", 4, SCE_GXM_ATTRIBUTE_FORMAT_F32, 1, 2}, {"aColor", 8, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0}};
            static const Wanted image[3] = {{"aPosition", 0, SCE_GXM_ATTRIBUTE_FORMAT_U16, 2, 0}, {"aPosition", 4, SCE_GXM_ATTRIBUTE_FORMAT_F32, 1, 2}, {"aTexcoord", 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0}};
            g_plain_color = make_vertex(sceGxmVertexProgramGetProgram(_vita2d_colorVertexProgram), flat, 3);
            g_plain_texture = make_vertex(sceGxmVertexProgramGetProgram(_vita2d_textureVertexProgram), image, 3);
            if (!g_plain_color || !g_plain_texture) return false;
            constexpr std::uint32_t kEach = kPlainVertices * sizeof(GpuVertex) + kPlainIndices * 2 + 128;
            if (!g_plain_room.start("gs_plain", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, (kEach * kFrames + 0xFFFu) & ~0xFFFu, SCE_GXM_MEMORY_ATTRIB_RW)) return false;
            for (Frame &f : frames_) {
                f.plain_vertices = static_cast<GpuVertex *>(g_plain_room.take(kPlainVertices * sizeof(GpuVertex), 64));
                f.plain_indices = static_cast<std::uint16_t *>(g_plain_room.take(kPlainIndices * 2, 64));
                if (!f.plain_vertices || !f.plain_indices) return false;
            }
        }
        const bool seen = sees_cache();
        note("vertices in the CPU's cache: the GPU %s", seen ? "sees them" : "does not see them");
        if (!seen) {
            g_vertices.stop();
            if (!buffers(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE)) return false;
        }
        for (const std::uint32_t rows : kTogether) add(*canvas(kRoomWidth, rows));
        for (const std::uint32_t lines : {448u, 448u, 392u, 336u, 280u}) add(*canvas(640, lines));
        if (!g_plain) {
            own_ = own_works();
            note("what stays the same is not told to the GPU again: %s", own_ ? "yes" : "no");
        }
        if (quick_ && !quick_right()) {
            hold_ = true;
            if (!quick_right()) quick_ = hold_ = false;
            note("the quick way for pixels: %s", quick_ ? "with colours kept between 0 and 1" : "no, the exact one");
        }
        start_models();
        return true;
    }

    bool own_works() {
        constexpr unsigned kSide = 64, kEach = 8, kCount = (kSide / kEach) * (kSide / kEach);
        const Handle to = target(kSide, kSide, false, kSide);
        if (!to) return false;
        std::uint8_t pattern[2][256];
        for (unsigned n = 0; n < 256; ++n) pattern[0][n] = static_cast<std::uint8_t>(n * 7 ^ n >> 3), pattern[1][n] = static_cast<std::uint8_t>(255 - n * 3);
        std::uint32_t colors[256];
        for (std::uint32_t n = 0; n < 256; ++n) colors[n] = (n * 0x01FD05u & 0xFFFFFFu) | (n / 2) << 24;
        const Handle images[2] = {texture(Format::Index8, 16, 16, pattern[0], 16, false), texture(Format::Index8, 16, 16, pattern[1], 16, false)};
        const std::uint32_t *tables[2] = {palette(256, colors), nullptr};
        for (std::uint32_t &c : colors) c ^= 0x3F7F1Fu;
        tables[1] = palette(256, colors);
        PixelKey plain;
        plain.write_rgb = 1;
        PixelKey solid = plain;
        solid.texture = solid.texture_alpha = solid.straight = 1;
        PixelKey tested = solid, foggy = solid, unit = solid, read = solid, cut = solid;
        tested.alpha_test = 1;
        foggy.fog = 1;
        unit.blend = unit.b = unit.d = unit.unit = 1;
        read.blend = read.b = read.d = 1;
        cut.clamp = 1;
        const PixelKey kinds[8] = {plain, solid, solid, tested, foggy, unit, read, cut};
        std::vector<std::uint32_t> pictures[2];
        for (const bool own : {false, true}) {
            own_ = own;
            finish();
            frames_[turn_].numbers_used = 0;
            std::fill_n(static_cast<std::uint32_t *>(images_[to].data), kSide * kSide, 0xFF406080u);
            bind(to, 0, 0);
            std::uint32_t chance = 12345;
            const auto one_of = [&](std::uint32_t n) { return (chance = chance * 1103515245u + 12345u) >> 16 & (n - 1); };
            Draw d;
            d.scale[0] = d.scale[1] = 1.0f / 16.0f;
            d.texture_scale[0] = d.texture_scale[1] = 1;
            d.scissor[2] = d.scissor[3] = kSide;
            d.alpha_low = 0.1f, d.alpha_high = 1;
            for (unsigned n = 0; n < kCount * 2; ++n) {
                const unsigned at = n % kCount, x = at % (kSide / kEach) * kEach, y = at / (kSide / kEach) * kEach;
                if (!one_of(2)) d.pixel = kinds[one_of(8)];
                if (!one_of(2)) d.texture = images[one_of(2)];
                if (!one_of(4)) d.palette = tables[one_of(2)];
                if (!one_of(4)) d.linear = one_of(2);
                if (!one_of(4)) d.texture_offset[0] = static_cast<float>(one_of(4)) * 0.25f, d.texture_scale[1] = static_cast<float>(1 + one_of(2));
                if (!one_of(4)) d.fix = static_cast<float>(one_of(4)) * 0.25f, d.alpha_low = static_cast<float>(one_of(4)) * 0.1f;
                if (!one_of(4)) d.fog[0] = static_cast<float>(one_of(8)) * 0.1f, d.fog[2] = 0.7f;
                if (!one_of(4)) d.clamp[0] = d.clamp[1] = static_cast<float>(one_of(4)) * 0.1f, d.clamp[2] = d.clamp[3] = 0.9f;
                GpuVertex *const v = frames_[turn_].vertices + n * 4;
                for (std::uint32_t k = 0; k < 4; ++k) {
                    GpuVertex one{};
                    one.x = static_cast<std::uint16_t>((x + (k & 1u) * kEach) * 16), one.y = static_cast<std::uint16_t>((y + (k >> 1) * kEach) * 16);
                    one.r = static_cast<std::uint8_t>(one_of(128)), one.g = 90, one.b = static_cast<std::uint8_t>(one_of(128)), one.a = 128, one.fog = static_cast<std::uint8_t>(100 + one_of(128));
                    one.s = k & 1u ? 1 : 0, one.t = k & 2u ? 1 : 0, one.q = 1;
                    v[k] = one;
                }
                static const std::uint16_t corners[6] = {0, 1, 2, 2, 1, 3};
                std::memcpy(frames_[turn_].indices + n * 6, corners, sizeof corners);
                d.first_vertex = n * 4, d.first_index = n * 6, d.indices = 6;
                draw(d);
            }
            finish();
            const auto *const from = static_cast<const std::uint32_t *>(images_[to].data);
            pictures[own].assign(from, from + kSide * kSide);
        }
        frames_[turn_].numbers_used = 0;
        unsigned other = 0, touched = 0;
        for (std::size_t n = 0; n < pictures[0].size(); ++n) other += pictures[0][n] != pictures[1][n], touched += pictures[0][n] != 0xFF406080u;
        if (other || touched < kSide * kSide / 2) note("told once: %u of %u pixels are others, %u drawn to", other, kSide * kSide, touched);
        bind(0, 0, 0);
        own_ = false;
        free_texture(images[0], false), free_texture(images[1], false);
        free_target(to);
        return !other && touched >= kSide * kSide / 2;
    }

    bool quick_right() {
        const ps2::models::Pixels c = ps2::models::check_pixels(*this, [this](bool exactly) { slow_ = exactly; });
        slow_ = false;
        finish();
        note("the quick pixel programs%s: %u of %u are not like the exact ones%s", hold_ ? ", colours kept between 0 and 1" : "", c.wrong, c.kinds, c.text.c_str());
        return !c.wrong;
    }

    void start_models() {
        if (!g_models.start("gs_models", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, kModelBytes, SCE_GXM_MEMORY_ATTRIB_READ)) return;
        models_ = {static_cast<std::uint8_t *>(g_models.take(kModelBytes, 4096)), kModelBytes, 15, true};
        if (g_plain) {
            static const Wanted flat[2] = {{"aPosition", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0}, {"aColor", 12, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0}};
            static const Wanted image[2] = {{"aPosition", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0}, {"aTexcoord", 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0}};
            g_plain_model_color = make_vertex(sceGxmVertexProgramGetProgram(_vita2d_colorVertexProgram), flat, 2);
            g_plain_model_texture = make_vertex(sceGxmVertexProgramGetProgram(_vita2d_textureVertexProgram), image, 2);
            if (!g_plain_model_color || !g_plain_model_texture) models_ = {};
            return;
        }
        make_looks(false);
        std::uint32_t there = 0;
        for (int l = 0; l < static_cast<int>(kLooks); ++l) there |= g_looks[0][l].good ? 1u << l : 0u;
        if (quick_) make_looks(true);
        ps2::models::Checked c;
        if (there & 1u) {
            const SceUInt64 from = sceKernelGetProcessTimeWide();
            c = ps2::models::check(*this);
            if (own_ && (c.looks & there) != there) {
                own_ = false;
                const ps2::models::Checked other = ps2::models::check(*this);
                if ((other.looks & there) == (c.looks & there)) own_ = true;
                else c = other, note("with everything told again there are more models: %X", static_cast<unsigned>(other.looks));
            }
            note("models: looks %X, sides %d, depth %d, any triangle %d (%.0f ms); not right: %s", static_cast<unsigned>(c.looks), c.sides, c.depth, c.cuts, static_cast<double>(sceKernelGetProcessTimeWide() - from) / 1000.0, c.failed.c_str());
            for (int round = 0; round < 3 && (!c.sides || !c.cuts); ++round) {
                const bool sides = turned_, depths = upside_down_;
                if (!c.sides) turned_ = !turned_;
                else upside_down_ = !upside_down_;
                const ps2::models::Checked other = ps2::models::check(*this);
                note("models%s%s: looks %X, sides %d, depth %d, any triangle %d; not right: %s", turned_ ? ", other sides" : "", upside_down_ ? ", depths turned" : "", static_cast<unsigned>(other.looks), other.sides, other.depth, other.cuts, other.failed.c_str());
                if (static_cast<int>(other.sides) + other.depth + other.cuts < static_cast<int>(c.sides) + c.depth + c.cuts || (c.sides && other.cuts == c.cuts)) {
                    turned_ = sides, upside_down_ = depths;
                    break;
                }
                c = other;
            }
            finish();
        }
        models_.looks = c.looks & there;
        models_.cuts = c.cuts;
        if (!models_.looks) {
            models_ = {};
            g_models.stop();
        }
    }

    bool buffers(SceKernelMemBlockType type) {
        constexpr std::uint32_t kEach = kVertices * sizeof(GpuVertex) + kIndices * 2, kStrips = kStripVertices * sizeof(GpuVertex) + kStripIndices * 2;
        if (!g_vertices.start("gs_vertices", type, ((kEach + kNumbers) * kFrames + kStrips + 4096 + 0xFFFu) & ~0xFFFu, SCE_GXM_MEMORY_ATTRIB_RW)) return false;
        for (Frame &f : frames_) {
            f.vertices = static_cast<GpuVertex *>(g_vertices.take(kVertices * sizeof(GpuVertex), 64));
            f.indices = static_cast<std::uint16_t *>(g_vertices.take(kIndices * 2, 64));
            f.numbers = static_cast<std::uint8_t *>(g_vertices.take(kNumbers, 64));
            if (!f.vertices || !f.indices || !f.numbers) return false;
        }
        stream_.vertices = static_cast<GpuVertex *>(g_vertices.take(kStripVertices * sizeof(GpuVertex), 64));
        stream_.indices = static_cast<std::uint16_t *>(g_vertices.take(kStripIndices * 2, 64));
        stream_.vertex_room = kStripVertices;
        stream_.index_room = kStripIndices;
        return stream_.vertices && stream_.indices;
    }

    bool sees_cache() {
        const Handle to = target(64, 32, false, 32);
        if (!to) return false;
        Draw d;
        d.pixel.write_rgb = d.pixel.write_a = 1;
        d.scale[0] = d.scale[1] = 1.0f / 16.0f;
        d.indices = 6;
        d.scissor[2] = 64, d.scissor[3] = 32;
        bool good = true;
        bind(to, 0, 0);
        for (std::uint32_t round = 0; round < 6; ++round) {
            const std::uint32_t paint = 0xFF102030u + round * 0x00271D13u;
            for (std::uint32_t k = 0; k < 4; ++k) {
                GpuVertex v{};
                v.x = k & 1u ? 64 * 16 : 0, v.y = k & 2u ? 32 * 16 : 0, v.q = 1.0f;
                std::memcpy(&v.r, &paint, 4);
                frames_[turn_].vertices[k] = v;
            }
            static const std::uint16_t corners[6] = {0, 1, 2, 2, 1, 3};
            std::memcpy(frames_[turn_].indices, corners, sizeof corners);
            draw(d);
            if (!drawing_) return false;
            finish();
            const auto *const pixels = static_cast<const volatile std::uint32_t *>(images_[to].data);
            for (const std::uint32_t at : {64u * 3 + 5, 64u * 16 + 32, 64u * 28 + 60}) good &= ((pixels[at] ^ paint) & 0xFFFFFFu) == 0;
            if (!good) note("round %u: %08X instead of %08X", static_cast<unsigned>(round), static_cast<unsigned>(pixels[64 * 16 + 32]), static_cast<unsigned>(paint));
        }
        bind(0, 0, 0);
        release(to);
        return good;
    }

    GpuVertex *vertices(std::uint32_t count, std::uint32_t &first) override {
        Frame &f = frames_[writing_turn_];
        if (f.vertex_count + count > kVertices) return nullptr;
        first = f.vertex_count;
        f.vertex_count += count;
        return f.vertices + first;
    }
    std::uint16_t *indices(std::uint32_t count, std::uint32_t &first) override {
        Frame &f = frames_[writing_turn_];
        if (f.index_count + count > kIndices) return nullptr;
        first = f.index_count;
        f.index_count += count;
        return f.indices + first;
    }

    Stream stream() override { return stream_; }
    Models models() override { return models_; }
    std::uint32_t finished() override {
        std::uint32_t last = 0;
        for (const Frame &f : frames_) {
            const std::uint32_t here = *f.done.address;
            last = std::max(last, here);
        }
        return last;
    }

    ps2::ipu::film::Room film_room() override {
        constexpr std::uint32_t kBytes = 640 * 448 * 4;
        while (film_.pictures && !(film_.at = static_cast<std::uint8_t *>(g_video.take(film_.pictures * kBytes, 64)))) --film_.pictures;
        film_.bytes = kBytes;
        return film_;
    }
    Handle film(const std::uint8_t *pixels, std::uint32_t, std::uint32_t w, std::uint32_t h) override {
        for (const Handle f : films_)
            if (images_[f].data == pixels && images_[f].width == w && images_[f].height == h) return f;
        Image m;
        m.width = w;
        m.height = h;
        m.data = const_cast<std::uint8_t *>(pixels);
        const int e = sceGxmTextureInitLinear(&m.texture, m.data, SCE_GXM_TEXTURE_FORMAT_A8B8G8R8, w, h, 0);
        if (e < 0) note("film %ux%u: %08X", w, h, static_cast<unsigned>(e));
        sceGxmTextureSetUAddrMode(&m.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&m.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        films_.push_back(keep(m));
        return films_.back();
    }
    Handle texture(Format format, std::uint32_t w, std::uint32_t h, const void *pixels, std::uint32_t from_stride, bool far) override {
        Image m;
        m.width = std::max(w, 8u);
        m.height = h;
        const unsigned bits = format == Format::Rgba8 ? 32 : format == Format::Index8 ? 8 : 4;
        const unsigned row = w * bits / 8, stride = m.width * bits / 8;
        const bool turned = pixels && w == m.width && swizzle::fits(w, h);
        if (turned && far) m.sizes = swizzle::sizes(w, h);
        m.bytes = 0;
        for (unsigned k = 0; k < m.sizes; ++k) m.bytes += (stride >> k) * (h >> k);
        m.bytes = std::max(m.bytes, 16u);
        m.data = g_video.take(m.bytes, 16);
        if (!m.data) {
            m.data = g_shared.take(m.bytes, 16);
            m.video = false;
        }
        if (!m.data) return 0;
        if (turned) {
            auto *to = static_cast<std::uint8_t *>(m.data);
            for (unsigned k = 0; k < m.sizes; ++k) to = swizzle::blocks(to, static_cast<const std::uint8_t *>(pixels), w >> k, h >> k, from_stride, bits, 1u << k);
        }
        for (std::uint32_t y = 0; pixels && !turned && y < h; ++y) {
            auto *const to = static_cast<std::uint8_t *>(m.data) + static_cast<std::size_t>(y) * stride;
            const auto *const from = static_cast<const std::uint8_t *>(pixels) + static_cast<std::size_t>(y) * from_stride;
            if (row == stride) std::memcpy(to, from, row);
            else
                for (unsigned x = 0; x < stride; x += std::max(row, 1u)) std::memcpy(to + x, from, std::min(std::max(row, 1u), stride - x));
        }
        const SceGxmTextureFormat f = format == Format::Rgba8 ? SCE_GXM_TEXTURE_FORMAT_A8B8G8R8 : format == Format::Index8 ? SCE_GXM_TEXTURE_FORMAT_P8_ABGR : SCE_GXM_TEXTURE_FORMAT_P4_ABGR;
        const int e = turned ? sceGxmTextureInitSwizzled(&m.texture, m.data, f, w, h, m.sizes) : sceGxmTextureInitLinear(&m.texture, m.data, f, m.width, h, 0);
        if (e < 0) note("texture %ux%u format %d: %08X", m.width, h, static_cast<int>(format), static_cast<unsigned>(e));
        sceGxmTextureSetUAddrMode(&m.texture, SCE_GXM_TEXTURE_ADDR_REPEAT);
        sceGxmTextureSetVAddrMode(&m.texture, SCE_GXM_TEXTURE_ADDR_REPEAT);
        return keep(m);
    }
    std::uint32_t *palette(std::uint32_t colors, const std::uint32_t *rgba) override {
        auto *p = static_cast<std::uint32_t *>(g_shared.take(colors * 4, SCE_GXM_PALETTE_ALIGNMENT));
        if (!p) p = static_cast<std::uint32_t *>(g_video.take(colors * 4, SCE_GXM_PALETTE_ALIGNMENT));
        if (p) std::memcpy(p, rgba, colors * 4);
        return p;
    }
    void free_texture(Handle h, bool idle) override {
        if (idle && last_used_[h] + kFrames + kAhead <= writing_frame_) release(h);
        else gone_.push_back({h, nullptr, 0, writing_frame_});
    }
    void free_palette(std::uint32_t *p, std::uint32_t colors) override { gone_.push_back({0, p, colors, writing_frame_}); }
    void free_target(Handle h) override {
        if (!split_ && (h == color_ || h == depth_)) end();
        gone_.push_back({h, nullptr, 0, writing_frame_});
    }

    Handle target(std::uint32_t w, std::uint32_t height, bool depth, std::uint32_t h) override {
        Image m;
        m.width = w;
        m.height = height;
        m.lines = h;
        m.is_target = true;
        m.is_depth = depth;
        m.bytes = w * ((h + 31) & ~31u) * 4;
        m.data = g_video.take(m.bytes, depth ? SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT : 256);
        if (!m.data) {
            note("no memory left for a %ux%u target", w, h);
            return 0;
        }
        if (depth && upside_down_) std::fill_n(static_cast<float *>(m.data), m.bytes / 4, 1.0f);
        else std::memset(m.data, 0, m.bytes);
        int e;
        if (depth) {
            e = sceGxmDepthStencilSurfaceInit(&m.depth, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, w, m.data, nullptr);
            sceGxmDepthStencilSurfaceSetBackgroundDepth(&m.depth, upside_down_ ? 1.0f : 0.0f);
            sceGxmDepthStencilSurfaceSetForceLoadMode(&m.depth, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
            sceGxmDepthStencilSurfaceSetForceStoreMode(&m.depth, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        } else {
            e = sceGxmColorSurfaceInit(&m.color, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, w, m.data);
            sceGxmTextureInitLinear(&m.texture, m.data, SCE_GXM_TEXTURE_FORMAT_A8B8G8R8, w, h, 0);
            sceGxmTextureSetUAddrMode(&m.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
            sceGxmTextureSetVAddrMode(&m.texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
        }
        if (e < 0) note("target %ux%u: %08X", w, h, static_cast<unsigned>(e));
        return keep(m);
    }

    void run_bind(Handle color, Handle depth, unsigned how) {
        if (const Image *const c = color ? &images_[color] : nullptr; c && c->room >= 0 && span_.rows && static_cast<unsigned>(c->room) == span_.room && c->row >= span_.row && c->row + c->lines <= span_.row + span_.rows && (!depth || (how & kOwn))) {
            color_ = color;
            depth_ = depth ? kOwnDepth : 0;
            if (drawing_) go_to_part();
            return;
        }
        if (drawing_ && color == color_ && depth == depth_) return;
        end();
        span_.rows = 0;
        color_ = color;
        depth_ = depth;
        how_ = how;
    }
    void run_together(unsigned room, unsigned row, unsigned rows, bool deep) {
        end();
        span_ = {room, row, rows, deep};
        color_ = depth_ = 0;
    }
    void go_to_part() {
        const Image &c = images_[color_];
        top_ = c.row - span_.row;
        const float w = static_cast<float>(c.width) * 0.5f, h = static_cast<float>(c.lines) * 0.5f;
        sceGxmSetViewport(context_, w, w, static_cast<float>(top_) + h, -h, 0.5f, 0.5f);
        state_ = -1;
    }
    void clip(const Image &c, const Draw &d) {
        unsigned now[4] = {0, top_, c.width - 1, top_ + c.lines - 1};
        if (d.pixel.scissor) {
            const unsigned left = d.scissor[0], top = d.scissor[1] * c.lines / c.height, right = d.scissor[2], bottom = (d.scissor[3] * c.lines + c.height - 1) / c.height;
            now[0] = std::min(left, c.width - 1), now[2] = std::clamp(right, left + 1, c.width) - 1;
            now[1] = top_ + std::min(top, c.lines - 1), now[3] = top_ + std::clamp(bottom, top + 1, c.lines) - 1;
        }
        if (!std::memcmp(now, clip_, sizeof now)) return;
        std::memcpy(clip_, now, sizeof now);
        sceGxmSetRegionClip(context_, SCE_GXM_REGION_CLIP_OUTSIDE, now[0], now[1], now[2], now[3]);
    }

    static bool k_shines(const Draw &d) { return d.pixel.shine(); }
    void *numbers(unsigned bytes) {
        Frame &f = frames_[turn_];
        if (f.numbers_used + bytes > kNumbers) return nullptr;
        void *const to = f.numbers + f.numbers_used;
        f.numbers_used += (bytes + 15u) & ~15u;
        return to;
    }
    static bool same_words(const float *a, const float *b, unsigned count) {
        const auto *x = reinterpret_cast<const std::uint32_t *>(a), *y = reinterpret_cast<const std::uint32_t *>(b);
        std::uint32_t other = 0;
        for (unsigned k = 0; k < count; ++k) other |= x[k] ^ y[k];
        return !other;
    }
    static bool goes_on(const Draw &a, const Draw &b) {
        const PixelKey k = b.pixel;
        if (a.pixel.bits != k.bits || !b.view || a.view != b.view || a.view_serial != b.view_serial || !b.view_serial || a.depth != b.depth || a.depth_write != b.depth_write) return false;
        if (!k.texture || k.special || k.own || k.tone || k.date || k.alpha_bits || !a.indices || !b.indices || !b.texture) return false;
        static_assert(offsetof(Draw, texture_scale) == offsetof(Draw, scale) + 12 && offsetof(Draw, texture_offset) == offsetof(Draw, scale) + 20 && offsetof(Draw, alpha_high) == offsetof(Draw, alpha_low) + 4 &&
                      offsetof(Draw, fix) == offsetof(Draw, alpha_low) + 8 && offsetof(Draw, bits) == offsetof(Draw, alpha_low) + 12 && offsetof(Draw, fog) == offsetof(Draw, alpha_low) + 20);
        return same_words(a.scale, b.scale, 7) && same_words(&a.alpha_low, &b.alpha_low, 8) && same_words(a.offset, b.offset, 3) && (!k.clamp || same_words(a.clamp, b.clamp, 4)) && (!k.scissor || !std::memcmp(a.scissor, b.scissor, sizeof a.scissor));
    }
    void run_draw(const Draw &d) {
        if (before_ && goes_on(*before_, d)) {
            PS2_SPAN_OF(hands(), kDraw);
            ++scene_draws_, ++before_program_->draws;
            look_at(d);
            triangles(d);
            before_ = &d;
            return;
        }
        before_ = nullptr;
        if (last_) end();
        Quick quick = quick_ && !slow_ ? quick_of(d) : Quick{};
        quick.hold = quick.on && hold_;
        if (quick.on && d.view && !g_looks[1][static_cast<int>(d.view->look)].good) quick = {};
        Program *with = &program(d.pixel, quick);
        if (quick.on && !with->good) {
            quick = {};
            with = &program(d.pixel, quick);
        }
        Program &p = *with;
        ++p.draws;
        if (!p.good && d.pixel.special && !g_plain) {
            Draw simple = d;
            simple.pixel.special = simple.pixel.tone = 0, simple.pixel.function = 0;
            static bool said = false;
            if (!std::exchange(said, true)) note("pixel program %08X is missing", static_cast<unsigned>(d.pixel.bits));
            return run_draw(simple);
        }
        if (!p.good || !d.indices || !begin()) return;
        PS2_SPAN_OF(hands(), kDraw);
        const Image &c = images_[color_];
        if (d.pixel.texture && !d.pixel.own && !d.texture) return;
        const LookProgram *const look = d.view && !g_plain ? &g_looks[quick.on][static_cast<int>(d.view->look)] : nullptr;
        const SceGxmVertexProgram *const vertex = look ? look->forms[static_cast<int>(d.view->form)] : !g_plain ? g_flat[quick.on].program : d.view ? (d.pixel.texture ? g_plain_model_texture : g_plain_model_color) : d.pixel.texture ? g_plain_texture : g_plain_color;
        if (!vertex) return;
        if (vertex_ != vertex) {
            vertex_ = vertex;
            sceGxmSetVertexProgram(context_, vertex);
            vertex_set_.of = nullptr, from_ = nullptr;
        }
        if (fragment_ != p.program) {
            fragment_ = p.program;
            sceGxmSetFragmentProgram(context_, p.program);
            pixel_set_.of = nullptr;
        }
        if (g_plain && k_shines(d)) return;
        const PixelKey k = d.pixel;
        const bool pixels = k.write_rgb || k.write_a || k.alpha_test || k.date || k.scissor || k.lines || k.tone;
        if (pixels_ != pixels) with_pixels(pixels);
        ++scene_draws_;
        clip(c, d);
        const float w = static_cast<float>(c.width), h = static_cast<float>(c.height);
        const float deep = upside_down_ ? -1.9998f : 1.9998f;
        const float scale[4] = {d.scale[0] * 2 / w, -d.scale[1] * 2 / h, d.scale[2] * deep, 0};
        const float offset[4] = {(d.offset[0] + 0.5f) * 2 / w - 1, 1 - (d.offset[1] + 0.5f) * 2 / h, d.offset[2] * deep - deep * 0.5f, 0};
        const float map[4] = {d.texture_scale[0], d.texture_scale[1], d.texture_offset[0], d.texture_offset[1]};
        void *u = nullptr;
        if (own_ && !g_plain && (look ? look->bytes : g_flat[quick.on].bytes)) {
            alignas(16) float now[24];
            std::memcpy(now, scale, 16), std::memcpy(now + 4, offset, 16), std::memcpy(now + 8, map, 16), std::memcpy(now + 12, quick.fog, 16), std::memcpy(now + 16, quick.how, 16);
            Set &set = vertex_set_;
            const std::uint32_t view = look ? d.view_serial : 1;
            if (set.of != vertex || set.view != view || !view || !same_words(set.numbers, now, 20)) {
                alignas(16) float all[256];
                unsigned bytes;
                if (look) {
                    const View &v = *d.view;
                    const float fine[4] = {v.one, v.texel, v.limit, 0}, power[4] = {v.power[0], v.power[1], v.power[2], 0};
                    const float *const from[kParts] = {scale, offset, map, v.matrix[0], v.matrix[1], v.matrix[2], v.matrix[3], v.scale, v.base, fine, power, quick.fog, quick.how, v.light[0]};
                    for (unsigned k = 0; k < kParts - 1; ++k)
                        if (look->at[k] != ~0u) std::memcpy(all + look->at[k], from[k], 16);
                    ps2::copy_words(all + look->at[kParts - 1], from[kParts - 1], kLights[static_cast<int>(v.look)] * 16);
                    bytes = look->bytes;
                } else {
                    const Flat &f = g_flat[quick.on];
                    for (unsigned k = 0; k < 5; ++k)
                        if (f.at[k] != ~0u) std::memcpy(all + f.at[k], now + k * 4, 16);
                    bytes = f.bytes;
                }
                if (void *const to = numbers(bytes)) {
                    ps2::copy_words(to, all, std::min<unsigned>(bytes, sizeof all));
                    sceGxmSetVertexDefaultUniformBuffer(context_, to);
                    set.of = vertex, set.view = view;
                    std::memcpy(set.numbers, now, 80);
                } else {
                    sceGxmReserveVertexDefaultUniformBuffer(context_, &u);
                    std::memcpy(u, all, bytes);
                    set.of = nullptr;
                }
            }
        } else sceGxmReserveVertexDefaultUniformBuffer(context_, &u), vertex_set_.of = nullptr;
        if (!u) {
        } else if (look) {
            const View &v = *d.view;
            const float fine[4] = {v.one, v.texel, v.limit, 0}, power[4] = {v.power[0], v.power[1], v.power[2], 0};
            const float *const from[kParts] = {scale, offset, map, v.matrix[0], v.matrix[1], v.matrix[2], v.matrix[3], v.scale, v.base, fine, power, quick.fog, quick.how, v.light[0]};
            const unsigned lights = kLights[static_cast<int>(v.look)] * 16;
            if (look->bytes) {
                alignas(16) float all[256];
                for (unsigned k = 0; k < kParts - 1; ++k)
                    if (look->at[k] != ~0u) std::memcpy(all + look->at[k], from[k], 16);
                std::memcpy(all + look->at[kParts - 1], from[kParts - 1], lights);
                std::memcpy(u, all, look->bytes);
            } else {
                for (unsigned k = 0; k < kParts; ++k)
                    if (look->parts[k]) sceGxmSetUniformDataF(u, look->parts[k], 0, k == kParts - 1 ? lights / 4 : 4, from[k]);
            }
        } else if (g_plain) {
            float m[16] = {scale[0], 0, 0, 0, 0, scale[1], 0, 0, 0, 0, scale[2], 0, offset[0], offset[1], offset[2], 1};
            if (d.view)
                for (int k = 0; k < 4; ++k) {
                    const float *const c = d.view->matrix[k], *const size = d.view->scale, *const base = d.view->base;
                    m[k * 4 + 0] = c[0] * size[0] * 16 * scale[0] + c[3] * (base[0] * 16 * scale[0] + offset[0]);
                    m[k * 4 + 1] = c[1] * size[1] * 16 * scale[1] + c[3] * (base[1] * 16 * scale[1] + offset[1]);
                    m[k * 4 + 2] = c[2] * size[2] * scale[2] + c[3] * (base[2] * scale[2] + offset[2]);
                    m[k * 4 + 3] = c[3];
                }
            const SceGxmProgramParameter *wvp = sceGxmProgramFindParameterByName(sceGxmVertexProgramGetProgram(vertex_), "wvp");
            if (wvp) sceGxmSetUniformDataF(u, wvp, 0, 16, m);
        } else {
            const Flat &f = g_flat[quick.on];
            sceGxmSetUniformDataF(u, f.scale, 0, 4, scale);
            sceGxmSetUniformDataF(u, f.offset, 0, 4, offset);
            sceGxmSetUniformDataF(u, f.map, 0, 4, map);
            if (quick.on) {
                sceGxmSetUniformDataF(u, f.mistiness, 0, 4, quick.fog);
                sceGxmSetUniformDataF(u, f.how, 0, 4, quick.how);
            }
        }
        if (p.uniforms) {
            const bool shines = k.shine();
            const float less = static_cast<float>(c.lines) / h, y = static_cast<float>(top_);
            float limits[4], test[4] = {quick.on ? quick.low : d.alpha_low, quick.on ? quick.high : d.alpha_high, d.fix, 0}, window[4];
            const float fog[4] = {d.fog[0], d.fog[1], d.fog[2], 1}, bits[4] = {d.bits[0], d.bits[1], 0, 0};
            std::memcpy(limits, d.clamp, 16);
            if (shines) {
                const float more = h / static_cast<float>(c.lines);
                limits[1] = d.clamp[1] * more, limits[3] = d.clamp[3] - y * d.clamp[1] * more;
                window[0] = d.alpha_low, window[1] = d.alpha_high, window[2] = d.bits[0], window[3] = d.bits[1];
                for (int n = 0; n < 3; ++n) test[n] = d.fog[n];
            } else window[0] = static_cast<float>(d.scissor[0]), window[1] = y + static_cast<float>(d.scissor[1]) * less, window[2] = static_cast<float>(d.scissor[2]), window[3] = y + static_cast<float>(d.scissor[3]) * less;
            const float *const from[6] = {limits, test, fog, window, bits, d.places ? d.places[0] : nullptr};
            const unsigned counts[6] = {4, 4, 4, 4, 4, 4 * k.places()};
            if (own_ && p.bytes) {
                alignas(16) float all[256] = {};
                for (unsigned n = 0; n < 6; ++n)
                    if (p.at[n] != ~0u && from[n]) ps2::copy_words(all + p.at[n], from[n], counts[n] * 4);
                Set &set = pixel_set_;
                if (set.of != p.program || p.bytes > sizeof set.numbers || !same_words(set.numbers, all, p.bytes / 4)) {
                    void *to = numbers(p.bytes);
                    if (to) sceGxmSetFragmentDefaultUniformBuffer(context_, to);
                    else sceGxmReserveFragmentDefaultUniformBuffer(context_, &to);
                    ps2::copy_words(to, all, std::min<unsigned>(p.bytes, sizeof all));
                    set.of = p.bytes <= sizeof set.numbers ? p.program : nullptr;
                    if (set.of) ps2::copy_words(set.numbers, all, std::min<unsigned>(p.bytes, sizeof set.numbers));
                }
            } else {
                void *f = nullptr;
                sceGxmReserveFragmentDefaultUniformBuffer(context_, &f);
                const SceGxmProgramParameter *const parts[6] = {p.limits, p.test, p.fog, p.window, p.bits, p.places};
                for (unsigned n = 0; n < 6; ++n)
                    if (parts[n] && from[n]) sceGxmSetUniformDataF(f, parts[n], 0, counts[n], from[n]);
                pixel_set_.of = nullptr;
            }
        }
        if (d.pixel.tone && !d.pixel.curve()) sceGxmSetFragmentTexture(context_, d.pixel.special ? 1 : 0, &tone_), unit_known_ = false;
        if (k.shine()) {
            SceGxmTexture t = images_[d.other].texture;
            sceGxmTextureSetUAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
            sceGxmTextureSetVAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
            if (const Image &m = images_[d.other]; m.room < 0 || m.width == kRoomWidth) sceGxmTextureSetMinFilter(&t, SCE_GXM_TEXTURE_FILTER_LINEAR);
            sceGxmTextureSetMagFilter(&t, SCE_GXM_TEXTURE_FILTER_LINEAR);
            sceGxmSetFragmentTexture(context_, 1, &t);
        }
        if (d.pixel.texture && !d.pixel.own && (!d.pixel.tone || d.pixel.special)) look_at(d);
        const SceGxmDepthFunc func = !depth_ || d.depth == Depth::Always ? SCE_GXM_DEPTH_FUNC_ALWAYS : d.depth == Depth::GreaterEqual ? (upside_down_ ? SCE_GXM_DEPTH_FUNC_LESS_EQUAL : SCE_GXM_DEPTH_FUNC_GREATER_EQUAL)
                                                                              : d.depth == Depth::Greater ? (upside_down_ ? SCE_GXM_DEPTH_FUNC_LESS : SCE_GXM_DEPTH_FUNC_GREATER) : SCE_GXM_DEPTH_FUNC_NEVER;
        const SceGxmDepthWriteMode write = depth_ && d.depth_write ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED;
        if (state_ != (static_cast<int>(func) | static_cast<int>(write))) {
            state_ = static_cast<int>(func) | static_cast<int>(write);
            sceGxmSetFrontDepthFunc(context_, func);
            sceGxmSetBackDepthFunc(context_, func);
            sceGxmSetFrontDepthWriteEnable(context_, write);
            sceGxmSetBackDepthWriteEnable(context_, write);
        }
        triangles(d);
        if (own_ && !g_plain && look) before_ = &d, before_program_ = &p;
    }
    void look_at(const Draw &d) {
        Image &m = images_[d.texture];
        const std::uint32_t ways = (d.edge[0] ? 1u : 0u) | (d.edge[1] ? 2u : 0u) | (d.linear ? 4u : 0u) | (d.view ? 8u : 0u);
        if (m.ways != ways || m.colors != d.palette) {
            SceGxmTexture t = m.texture;
            const bool narrow = m.room >= 0 && m.width < kRoomWidth;
            sceGxmTextureSetUAddrMode(&t, d.edge[0] || narrow || (m.width & (m.width - 1)) ? SCE_GXM_TEXTURE_ADDR_CLAMP : SCE_GXM_TEXTURE_ADDR_REPEAT);
            sceGxmTextureSetVAddrMode(&t, d.edge[1] || narrow || (m.height & (m.height - 1)) ? SCE_GXM_TEXTURE_ADDR_CLAMP : SCE_GXM_TEXTURE_ADDR_REPEAT);
            const SceGxmTextureFilter filter = d.linear ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT;
            if (!narrow) sceGxmTextureSetMinFilter(&t, filter);
            sceGxmTextureSetMagFilter(&t, filter);
            if (d.palette) sceGxmTextureSetPalette(&t, d.palette);
            if (m.sizes > 1) {
                if (d.view && d.linear) sceGxmTextureSetMipFilter(&t, SCE_GXM_TEXTURE_MIP_FILTER_ENABLED);
                else sceGxmTextureSetMipmapCount(&t, 1);
            }
            m.ready = t, m.ways = ways, m.colors = d.palette;
        }
        if (!own_ || !unit_known_ || std::memcmp(&unit_, &m.ready, sizeof unit_)) {
            sceGxmSetFragmentTexture(context_, 0, &m.ready);
            unit_ = m.ready, unit_known_ = true;
        }
    }
    void triangles(const Draw &d) {
        const SceGxmCullMode cull = !d.view || !d.view->turn ? SCE_GXM_CULL_NONE : ((d.view->scale[0] * d.view->scale[1] > 0) == (d.view->turn == 1)) != turned_ ? SCE_GXM_CULL_CCW : SCE_GXM_CULL_CW;
        if (cull_ != cull) {
            cull_ = cull;
            sceGxmSetCullMode(context_, cull);
        }
        const Frame &f = frames_[d.before ? (turn_ + kFrames - 1) % kFrames : turn_];
        const std::uint16_t *which = (d.stream || d.view ? stream_.indices : f.indices) + d.first_index;
        const void *from;
        if (d.view) {
            const std::uint8_t *const first = models_.memory + static_cast<std::size_t>(d.first_vertex) * kFormBytes[static_cast<int>(d.view->form)];
            from = g_plain ? plain_models(d, first, which) : first;
        } else {
            const GpuVertex *const first = (d.stream ? stream_.vertices : f.vertices) + d.first_vertex;
            from = g_plain && d.pixel.texture ? plain_texture(d, first, which) : first;
        }
        if (!from) return;
        if (!own_ || from_ != from) sceGxmSetVertexStream(context_, 0, from_ = from);
        sceGxmDraw(context_, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, which, d.indices);
    }

    template <class Make> const void *plain(const Draw &d, const std::uint16_t *&which, const Make &make) {
        std::uint32_t top = 0, bottom = 0xFFFF;
        for (std::uint32_t i = 0; i < d.indices; ++i) top = std::max<std::uint32_t>(top, which[i]), bottom = std::min<std::uint32_t>(bottom, which[i]);
        Frame &f = frames_[turn_];
        if (f.plain_vertex + top - bottom + 1 > kPlainVertices || f.plain_index + d.indices > kPlainIndices) return nullptr;
        GpuVertex *const v = f.plain_vertices + f.plain_vertex;
        std::uint16_t *const w = f.plain_indices + f.plain_index;
        f.plain_vertex += top - bottom + 1;
        f.plain_index += d.indices;
        for (std::uint32_t i = 0; i < d.indices; ++i) w[i] = static_cast<std::uint16_t>(which[i] - bottom);
        which = w;
        for (std::uint32_t i = 0; i <= top - bottom; ++i) make(v[i], bottom + i);
        return v;
    }
    const void *plain_texture(const Draw &d, const GpuVertex *from, const std::uint16_t *&which) {
        return plain(d, which, [&](GpuVertex &to, std::uint32_t n) {
            GpuVertex g = from[n];
            const float q = g.q == 0.0f ? 1.0f : g.q;
            g.s = g.s / q * d.texture_scale[0] + d.texture_offset[0];
            g.t = g.t / q * d.texture_scale[1] + d.texture_offset[1];
            to = g;
        });
    }
    const void *plain_models(const Draw &d, const std::uint8_t *from, const std::uint16_t *&which) {
        return plain(d, which, [&](GpuVertex &to, std::uint32_t n) {
            const std::uint8_t *const at = from + n * kFormBytes[static_cast<int>(d.view->form)];
            struct { float x, y, z; std::uint32_t paint; float s, t, none; } v{};
            static_assert(sizeof v == sizeof to);
            float st[2] = {};
            if (d.view->form == Form::Small) {
                std::int16_t p[6];
                std::memcpy(p, at, 12);
                v.x = p[0], v.y = p[1], v.z = p[2];
                if (!reflects(d.view->look)) st[0] = static_cast<float>(p[4]) / 4096, st[1] = static_cast<float>(p[5]) / 4096;
            } else {
                std::memcpy(&v.x, at, 12);
                std::memcpy(st, at + 16, 8);
            }
            std::memcpy(&v.paint, at + 12, 4);
            if (d.view->look == Look::Lamps || d.view->look == Look::Gleam) v.paint = 0xFF808080u;
            v.s = st[0] * d.texture_scale[0] + d.texture_offset[0];
            v.t = st[1] * d.texture_scale[1] + d.texture_offset[1];
            std::memcpy(&to, &v, sizeof v);
        });
    }

    void run_tone(const std::uint32_t *rgb) {
        std::uint32_t *to = tone_data_ + turn_ * 256;
        std::memcpy(to, rgb, 1024);
        sceGxmTextureInitLinear(&tone_, to, SCE_GXM_TEXTURE_FORMAT_A8B8G8R8, 256, 1, 0);
        sceGxmTextureSetMinFilter(&tone_, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMagFilter(&tone_, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetUAddrMode(&tone_, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&tone_, SCE_GXM_TEXTURE_ADDR_CLAMP);
    }
    void run_present(Handle target, float x, float y, float w, float h) {
        shown_texture_ = images_[target].texture;
        sceGxmTextureSetMinFilter(&shown_texture_, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetMagFilter(&shown_texture_, SCE_GXM_TEXTURE_FILTER_LINEAR);
        const float less = static_cast<float>(images_[target].lines) / static_cast<float>(images_[target].height);
        shown_ = {&shown_texture_, x, y * less, w, h * less, true, less};
        shown_gone_.store(false);
        shown_handle_ = target;
        last_ = drawing_ && color_ == target;
    }
    void run_frame(bool extra) {
        if (!drawing_) {
            const bool intact = shown_.intact;
            begin();
            shown_.intact = intact;
        }
        Frame &f = frames_[turn_];
        f.done.value = ++serial_;
        if (drawing_) end(&f.done);
        else *f.done.address = serial_;
        if (g_watch.on.load() && !g_watch.over.load()) g_watch.over.store(true);
        if (extra) last_extra_ = frame_;
        if (const bool whole = extra || frame_ - last_extra_ > 2; whole && g_watch.go >= 0 && !g_watch.on.load() && !g_watch.held.load() && (++g_watch.since >= 7 || ps2::timeline::g_on.load(std::memory_order_relaxed))) {
            g_watch.since = 0;
            g_watch.last_where = f.done.address, g_watch.last_value = f.done.value;
            g_watch.sent.store(0);
            g_watch.over.store(false);
            g_watch.on.store(true);
            sceKernelSignalSema(g_watch.go, 1);
        }
        if (++frame_ % 3600 == 1800 && g_tells.load(std::memory_order_relaxed)) tell_programs();
        turn_ = (turn_ + 1) % kFrames;
        frames_[turn_].plain_vertex = frames_[turn_].plain_index = 0;
        frames_[turn_].numbers_used = 0;
    }
    void pause() { end(); }

    void tell_programs() {
        std::vector<std::pair<std::uint32_t, std::uint64_t>> all;
        for (const auto &[which, p] : g_programs)
            if (p.draws) all.push_back({p.draws, which});
        std::sort(all.rbegin(), all.rend());
        std::string s;
        char part[64];
        for (std::size_t n = 0; n < std::min<std::size_t>(all.size(), 24); ++n) {
            Program &p = g_programs[all[n].second];
            std::snprintf(part, sizeof part, ", %08X%s %u: %u", static_cast<unsigned>(all[n].second), all[n].second >> 32 ? "q" : "", static_cast<unsigned>(p.draws), p.source ? static_cast<unsigned>(reinterpret_cast<const Head *>(p.source)->count) : 0u);
            s += part;
        }
        for (auto &[which, p] : g_programs) p.draws = 0;
        if (!s.empty()) note("  pixel programs, draws: instructions%s", s.c_str() + 1);
    }
    Picture shown_{};
    std::atomic<Handle> shown_handle_{0};
    std::atomic<bool> shown_gone_{false};

private:
    struct Frame {
        GpuVertex *vertices = nullptr;
        std::uint16_t *indices = nullptr;
        std::uint32_t vertex_count = 0, index_count = 0;
        GpuVertex *plain_vertices = nullptr;
        std::uint16_t *plain_indices = nullptr;
        std::uint32_t plain_vertex = 0, plain_index = 0;
        std::uint8_t *numbers = nullptr;
        unsigned numbers_used = 0;
        SceGxmNotification done{};
    };
    struct Slot {
        std::uint32_t value = 0;
        bool sent = false;
        int other = -1;
        std::uint32_t other_value = 0;
    };
    struct Order {
        enum Kind : std::uint8_t { kBind, kDraw, kMany, kTone, kPresent, kFrame, kFinish, kShow, kTogether } kind = kBind;
        std::uint32_t a = 0, b = 0, c = 0;
        const Draw *many = nullptr;
        float at[4] = {};
    };
    struct Batch {
        std::vector<Order> orders;
        std::vector<Draw> draws;
        std::vector<std::array<std::uint32_t, 256>> tones;
        std::vector<std::unique_ptr<View>> views;
        std::size_t views_used = 0;
        const View *view_of = nullptr;
        std::uint32_t view_serial = 0;
        Tag tag{};
    };
    static constexpr std::uint32_t kBatches = 12, kAhead = 2;

    Batch &page() { return batches_[written_.load(std::memory_order_relaxed) % kBatches]; }
    void hand_over() {
        if (page().orders.empty()) return;
        written_.fetch_add(1, std::memory_order_release);
        sceKernelSignalSema(there_, 1);
        while (written_.load(std::memory_order_relaxed) - done_.load(std::memory_order_acquire) >= kBatches - 1) wait_for_other();
    }
    void wait_for_other() {
        const SceUInt64 from = sceKernelGetProcessTimeWide();
        {
            PS2_SPAN(g_drawing, kWaiting);
            wanted_.store(1);
            SceUInt left = 1000;
            sceKernelWaitSema(back_, 1, &left);
        }
        ps2::gs::queue::add_waited(ps2::gs::queue::Role::Render, sceKernelGetProcessTimeWide() - from);
    }
    void finish_all() {
        if (!split_) return finish();
        Order o;
        o.kind = Order::kFinish;
        page().orders.push_back(o);
        hand_over();
        while (done_.load(std::memory_order_acquire) != written_.load(std::memory_order_relaxed)) wait_for_other();
    }

    Handle keep(const Image &m) {
        if (free_.empty()) {
            const Handle h = images_.add(m);
            if (h >= last_used_.size()) last_used_.resize(h + 256, 0);
            return h;
        }
        const Handle h = free_.back();
        free_.pop_back();
        images_[h] = m;
        last_used_[h] = 0;
        return h;
    }

    void release(Handle h) {
        if (h == shown_handle_.load(std::memory_order_relaxed)) shown_gone_.store(true);
        Image &m = images_[h];
        if (m.data) (m.video ? g_video : g_shared).give(m.data, m.bytes);
        m = Image{};
        free_.push_back(h);
    }

    struct Canvas {
        SceGxmRenderTarget *of[3] = {};
        unsigned count = 0, turn = 0, scenes = 0, width = 0, height = 0;
        std::uint32_t frame = 0, failed = 0;
        SceGxmRenderTarget *next() { return of[++turn % count]; }
    };
    bool add(Canvas &c) {
        SceGxmRenderTargetParams p{};
        p.width = static_cast<std::uint16_t>(c.width);
        p.height = static_cast<std::uint16_t>(c.height);
        p.scenesPerFrame = 8;
        p.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
        p.driverMemBlock = -1;
        int e = sceGxmCreateRenderTarget(&p, &c.of[c.count]);
        if ((e < 0 || !c.of[c.count]) && !c.count) {
            sceGxmFinish(context_);
            for (auto &[key, o] : canvases_)
                while (&o != &c && o.count > (o.frame + 300 < frame_ ? 0u : 1u)) sceGxmDestroyRenderTarget(o.of[--o.count]), --canvas_count_;
            e = sceGxmCreateRenderTarget(&p, &c.of[c.count]);
        }
        const bool good = e >= 0 && c.of[c.count];
        if (good) ++c.count, ++canvas_count_;
        note("drawing area %ux%u: %08X, %u of them, %u in all", c.width, c.height, static_cast<unsigned>(e), c.count, canvas_count_);
        return good;
    }
    Canvas *canvas(unsigned w, unsigned h) {
        Canvas &c = canvases_[w << 16 | h];
        c.width = w, c.height = h;
        return &c;
    }
    SceGxmRenderTarget *area(Canvas &c) {
        if (c.frame != frame_) c.frame = frame_, c.scenes = 0;
        ++c.scenes;
        if (!c.count) {
            if (c.failed && frame_ - c.failed < 120) return nullptr;
            if (!add(c)) {
                c.failed = std::max(frame_, 1u);
                return nullptr;
            }
        } else if (c.scenes > c.count * 2 + 1 && c.count < 3 && canvas_count_ < 24) add(c);
        return c.next();
    }

    bool begin() {
        if (drawing_) return true;
        if (!color_) return false;
        Image &c = images_[color_];
        const bool parts = span_.rows != 0;
        if (!c.is_target || c.is_depth || (!parts && depth_ && images_[depth_].lines < c.lines)) return false;
        if (!parts && !c.canvas) c.canvas = canvas(c.width, c.lines);
        PS2_SPAN_OF(hands(), kSceneBegin);
        SceGxmRenderTarget *const where = area(parts ? *canvas(kRoomWidth, span_.rows) : *static_cast<Canvas *>(c.canvas));
        if (!where) return false;
        bool deep = depth_ != 0;
        if (parts) {
            sceGxmColorSurfaceInit(&now_color_, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, kRoomWidth, span_.rows, kRoomWidth, rooms_[span_.room] + span_.row * kRoomWidth);
            if ((deep = span_.deep)) {
                if (!own_depths_ && !(own_depths_ = g_video.take(kRoomWidth * kRoomRows * 4, SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT))) return false;
                sceGxmDepthStencilSurfaceInit(&now_depth_, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, kRoomWidth, own_depths_, nullptr);
                sceGxmDepthStencilSurfaceSetBackgroundDepth(&now_depth_, upside_down_ ? 1.0f : 0.0f);
            }
        } else {
            now_color_ = c.color;
            if (deep) {
                now_depth_ = images_[depth_].depth;
                if (how_ & kNew) sceGxmDepthStencilSurfaceSetForceLoadMode(&now_depth_, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
                if (how_ & kLast) sceGxmDepthStencilSurfaceSetForceStoreMode(&now_depth_, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
            }
        }
        const int e = sceGxmBeginScene(context_, 0, where, nullptr, nullptr, nullptr, &now_color_, deep ? &now_depth_ : nullptr);
        if (e < 0) {
            note("scene %ux%u: %08X", parts ? kRoomWidth : c.width, parts ? span_.rows : c.height, static_cast<unsigned>(e));
            return false;
        }
        drawing_ = true;
        scene_draws_ = 0;
        before_ = nullptr;
        if (color_ == shown_handle_.load(std::memory_order_relaxed)) shown_.intact = false;
        vertex_ = nullptr;
        fragment_ = nullptr;
        vertex_set_.of = pixel_set_.of = nullptr;
        unit_known_ = false;
        from_ = nullptr;
        state_ = -1;
        cull_ = SCE_GXM_CULL_NONE;
        const unsigned right = (parts ? kRoomWidth : c.width) - 1, bottom = (parts ? span_.rows : c.lines) - 1;
        sceGxmSetDefaultRegionClipAndViewport(context_, right, bottom);
        clip_[0] = clip_[1] = 0, clip_[2] = right, clip_[3] = bottom;
        top_ = 0;
        if (parts) go_to_part();
        sceGxmSetCullMode(context_, SCE_GXM_CULL_NONE);
        sceGxmSetTwoSidedEnable(context_, SCE_GXM_TWO_SIDED_DISABLED);
        return true;
    }
    void with_pixels(bool on) {
        pixels_ = on;
        const SceGxmFragmentProgramMode mode = on ? SCE_GXM_FRAGMENT_PROGRAM_ENABLED : SCE_GXM_FRAGMENT_PROGRAM_DISABLED;
        sceGxmSetFrontFragmentProgramEnable(context_, mode);
        sceGxmSetBackFragmentProgramEnable(context_, mode);
    }
    void end(const SceGxmNotification *done = nullptr) {
        last_ = false;
        if (!drawing_) return;
        PS2_SPAN_OF(hands(), kSceneEnd);
        if (!pixels_) with_pixels(true);
        Watch &w = g_watch;
        const unsigned n = w.sent.load(std::memory_order_relaxed);
        if (w.on.load(std::memory_order_relaxed) && !w.over.load(std::memory_order_relaxed) && n < Watch::kScenes) {
            Watch::Scene &s = w.scenes[n];
            SceGxmNotification mine;
            if (!done) {
                mine.address = sceGxmGetNotificationRegion() + Watch::kFirst + n;
                mine.value = ++w.serial;
                done = &mine;
            }
            s.where = done->address;
            s.value = done->value;
            if (span_.rows) s.width = kRoomWidth, s.height = s.lines = span_.rows;
            else s.width = images_[color_].width, s.height = images_[color_].height, s.lines = images_[color_].lines;
            s.draws = scene_draws_;
            s.sent = sceKernelGetProcessTimeWide();
            sceGxmEndScene(context_, nullptr, done);
            w.sent.store(n + 1, std::memory_order_release);
        } else sceGxmEndScene(context_, nullptr, done);
        drawing_ = false;
    }
    void finish() {
        const SceUInt64 from = sceKernelGetProcessTimeWide();
        end();
        PS2_SPAN_OF(hands(), kGpu);
        sceGxmFinish(context_);
        g_waited_us += static_cast<double>(sceKernelGetProcessTimeWide() - from);
    }

    unsigned scene_draws_ = 0;
    bool quick_ = false;
    bool slow_ = false;
    bool hold_ = false;
    bool pixels_ = true;
    SceGxmContext *context_ = nullptr;
    Images images_;
    SceGxmTexture shown_texture_{};
    std::vector<Handle> free_;
    std::vector<std::uint32_t> last_used_ = std::vector<std::uint32_t>(256);
    std::vector<Gone> gone_;
    std::unordered_map<unsigned, Canvas> canvases_;
    unsigned canvas_count_ = 0;
    Frame frames_[kFrames];
    Stream stream_{};
    ps2::ipu::film::Room film_{nullptr, 6, 0};
    std::vector<Handle> films_;
    std::uint32_t turn_ = 0, serial_ = 0, frame_ = 0;
    Handle color_ = 0, depth_ = 0;
    unsigned how_ = 0;
    static constexpr Handle kOwnDepth = ~0u;
    struct { unsigned room = 0, row = 0, rows = 0; bool deep = false; } span_;
    unsigned top_ = 0, clip_[4] = {};
    SceGxmColorSurface now_color_{};
    SceGxmDepthStencilSurface now_depth_{};
    std::uint32_t *rooms_[kRooms] = {};
    void *own_depths_ = nullptr;
    std::vector<Handle> parts_[kFrames];
    std::size_t parts_used_ = 0;
    Slot slots_[kFrames];
    std::uint32_t writing_turn_ = 0, writing_serial_ = 0, writing_frame_ = 0;
    bool borrows_ = false;
    std::uint32_t last_extra_ = 0x80000000u;
    bool split_ = false;
    Batch batches_[kBatches];
    std::atomic<std::uint32_t> written_{0}, done_{0}, executed_{0}, wanted_{0};
    SceUID there_ = -1, back_ = -1;
    bool drawing_ = false, last_ = false;
    const SceGxmVertexProgram *vertex_ = nullptr;
    const SceGxmFragmentProgram *fragment_ = nullptr;
    struct Set {
        const void *of = nullptr;
        std::uint32_t view = 0;
        alignas(16) float numbers[32] = {};
    } vertex_set_, pixel_set_;
    SceGxmTexture unit_{};
    bool unit_known_ = false;
    const void *from_ = nullptr;
    const Draw *before_ = nullptr;
    Program *before_program_ = nullptr;
    bool own_ = false;
    int state_ = -1;
    SceGxmCullMode cull_ = SCE_GXM_CULL_NONE;
    bool turned_ = false, upside_down_ = false;
    Models models_{};
    std::uint32_t *tone_data_ = nullptr;
    SceGxmTexture tone_{};
} g_gxm;

}

Backend *make_backend(const char *folder) {
    g_folder = folder;
    sceIoMkdir(folder, 0777);
    return g_gxm.start() ? &g_gxm : nullptr;
}

bool picture(Picture &p) {
    p = g_gxm.shown_;
    if (g_gxm.shown_gone_.load()) p.intact = false;
    return p.texture;
}
bool split() {
    g_gxm.split();
    return g_gxm.is_split();
}
bool execute(int timeout_ms, Tag &tag) { return g_gxm.execute(static_cast<SceUInt>(timeout_ms) * 1000u, tag); }
void show_after(const Tag &tag) { g_gxm.show(tag); }

void pause() { g_gxm.pause(); }

const std::string &report() { return g_report; }
std::uint32_t programs_made() { return g_made; }
std::string gpu_times() {
    Watch &w = g_watch;
    w.held.store(true);
    for (int k = 0; k < 20 && w.on.load(); ++k) sceKernelDelayThread(10000);
    if (w.on.load() || !w.ready.load()) {
        w.held.store(false);
        return {};
    }
    std::string s;
    char part[128];
    SceUInt64 before = w.last_done;
    float busy = 0;
    const unsigned n = w.sent.load();
    for (unsigned k = 0; k < n; ++k) {
        const Watch::Scene &c = w.scenes[k];
        const float ms = w.busy(k, before);
        busy += ms;
        std::snprintf(part, sizeof part, "%s%ux%u %.1f (%u)", k ? ", " : "", c.width, c.lines, static_cast<double>(ms), c.draws);
        s += part;
    }
    std::snprintf(part, sizeof part, "lately %.1f + %.1f small + %.1f for all lines; %.1f ms of work, from the first scene to the end %.1f: ", static_cast<double>(w.rest.load()), static_cast<double>(w.small.load()), static_cast<double>(w.large.load()), static_cast<double>(busy), static_cast<double>(before - w.scenes[0].sent) / 1000.0);
    w.held.store(false);
    return part + s;
}
Work gpu_work() { return {g_watch.large.load(), g_watch.small.load(), g_watch.rest.load(), g_watch.looks.load()}; }

void start_watching(int core) {
    if (g_watch.go >= 0) return;
    g_watch.go = sceKernelCreateSema("gpu_watch", 0, 0, 1, nullptr);
    const SceUID t = sceKernelCreateThread("gpu_watch", watch_gpu, 0x10000100 - 30, 8 * 1024, 0, 0x10000 << core, nullptr);
    if (t >= 0) sceKernelStartThread(t, 0, nullptr);
}
std::uint32_t memory_used_kb() { return (g_video.used() + g_shared.used()) / 1024; }

void prepare_programs(void (*progress)(unsigned, unsigned)) {
    if (g_plain) return;
    std::vector<std::uint32_t> keys = {0x90381A0F, 0x10180069, 0x50088929, 0x10180029, 0x500889A9, 0x10188969, 0x1018000B, 0x1018B129, 0x40888909, 0x50C88909, 0x50888909, 0x40888919, 0x40088929,
                                       0x00180069, 0x00180029, 0x00180000, 0x00100000, 0x10080009, 0x00100029, 0x00080009, 0x0018B129, 0x4088C900, 0x10580029,
                                       0x001AB129, 0x00000000, 0x101AB129, 0x10100029, 0xD018910D, 0x9188000B, 0x50088920, 0x40888959, 0x40088920, 0x400889A9,
                                       0x10180020, 0x00180020, 0x1018B109, 0x10080029, 0x00188969, 0x10580069, 0x00580000, 0x00580029, 0x00500000, 0x00400000,
                                       0x10188929, 0x00188929, 0x50488929, 0x30000089, 0x40100000, 0x50180069, 0x40180000, 0x00580069, 0x40488929, 0x10180009,
                                       0x50088969, 0x40C88919, 0x504889A9, 0x50188969, 0x10588969, 0x10580020, 0x00080029, 0x40188969, 0x40188929, 0x10180079,
                                       0x1018006F, 0x00180079, 0x40C88900, 0x00880000, 0x5088C909, 0x50488920, 0x404889A9, 0x00C88909, 0x00588969, 0x00580020,
                                       0x5008D129, 0x40C88909, 0x40488920, 0x9088000B, 0x40888900, 0x40089129, 0x105AB129, 0x005AB129, 0x90180009, 0x50089129,
                                       0x10188939, 0x10180039, 0x01180000, 0x00C80000, 0x00189100, 0x0018006F, 0x00180039, 0x10480029, 0x00188939, 0x50188929,
                                       0x14180009, 0x1058B129, 0x00C80009, 0x00480029, 0x00089100, 0x9048081F, 0x5088C919, 0x50888929, 0x40888929, 0x40180069,
                                       0x40100029, 0x30100009, 0x18100029, 0x18100020, 0x10880029, 0x10880009, 0x10580009, 0x10500009, 0x10480009, 0x1018B120,
                                       0x10100049, 0x10088909, 0x08100029, 0x00880029, 0x0058B129, 0x00140000, 0x00088900, 0x9058121F, 0x9058081F, 0x50180029,
                                       0x50100029, 0x40C89119, 0x40088900, 0x10591109, 0x10580019, 0x1018B119, 0x10180021, 0x10100009, 0x08100020, 0x00889100,
                                       0x00888909, 0x00880009, 0x00180021, 0x9018080F, 0x50180079, 0x50180020, 0x5008D120, 0x40889119, 0x40889100, 0x10588929,
                                       0x10580079, 0x10580039, 0x10500029, 0x10488929, 0x10480020, 0x10400029, 0x10088929, 0x10088900, 0x10080020, 0x00889109,
                                       0x00588929, 0x00580079, 0x00580039, 0x00480020, 0x00400029, 0x0018B120, 0x00180009, 0x00088929, 0x00088920, 0x00888959,
                                       0x00888919, 0x00888900, 0x00195300, 0x100889A9, 0x00180060, 0x00089129, 0x000889A9, 0x5048C919, 0x1018C909, 0x00888929,
                                       0x00595300, 0x50195109, 0x10195109, 0x004889A9, 0x00488929, 0x001889A9, 0x50489129, 0x10500019, 0x10180019, 0x04180019,
                                       0x00C89119, 0x00C88919, 0x00C88900, 0x0088C919, 0x0088C900, 0x00880019, 0x00540000, 0x001AB139, 0x0018B139, 0x0018B119,
                                       0x00188979, 0x00180019, 0x0018000B, 0x00100039, 0x00089139, 0x000889B9, 0x00088979, 0x00088939, 0x00080019, 0x00000099,
                                       0x91880009, 0x4088F100, 0x4008F100, 0x50088939, 0x40088939, 0x1018002F, 0x0018002F, 0x5008892F, 0x4008892F, 0x40180029,
                                       0x14580009, 0x14580019};
    std::vector<std::uint64_t> all;
    const auto want = [&all](std::uint64_t one) { if (std::find(all.begin(), all.end(), one) == all.end()) all.push_back(one); };
    const auto usual = [&](std::uint32_t bits) {
        Draw d;
        d.pixel.bits = bits;
        d.alpha_high = 1;
        Quick quick = g_gxm.quick() ? quick_of(d) : Quick{};
        quick.hold = quick.on && g_gxm.holds();
        want(static_cast<std::uint64_t>(quick.bits()) << 32 | bits);
    };
    for (const std::uint32_t bits : keys) usual(bits);
    const std::vector<std::uint8_t> before = read_file(g_folder + "/needed2.bin"), data = read_file(g_folder + "/needed3.bin");
    for (std::size_t i = 0; i + 4 <= before.size(); i += 4) {
        std::uint32_t bits;
        std::memcpy(&bits, before.data() + i, 4);
        usual(bits);
    }
    for (std::size_t i = 0; i + 8 <= data.size(); i += 8) {
        std::uint64_t one;
        std::memcpy(&one, data.data() + i, 8);
        if (!(one >> 32) || (g_gxm.quick() && (one >> 34 & 1u) == g_gxm.holds())) want(one);
    }
    for (unsigned i = 0; i < all.size(); ++i) {
        PixelKey k;
        k.bits = static_cast<std::uint32_t>(all[i]);
        Quick quick;
        quick.on = all[i] >> 32 & 1u, quick.above = all[i] >> 33 & 1u, quick.hold = all[i] >> 34 & 1u;
        program(k, quick);
        progress(i + 1, static_cast<unsigned>(all.size()));
    }
    if (g_compiler) shark_end();
    g_compiler = false;
    unsigned good = 0;
    for (const auto &[bits, p] : g_programs) good += p.good;
    note("%u of %u pixel programs ready, %u compiled now", good, static_cast<unsigned>(g_programs.size()), static_cast<unsigned>(g_made));
}

double waited_ms() { return g_waited_us / 1000.0; }

void tell(bool yes) { g_tells.store(yes, std::memory_order_relaxed); }

}
