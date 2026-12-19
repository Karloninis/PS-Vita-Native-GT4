#include "gpu.hpp"
#include "note.hpp"
#include "shaders.h"

#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <vita2d.h>
#include <vitashark.h>

#include <cstdio>
#include <cstring>
#include <malloc.h>

extern "C" {
extern SceGxmVertexProgram *_vita2d_colorVertexProgram;
extern SceGxmFragmentProgram *_vita2d_colorFragmentProgram;
extern const SceGxmProgramParameter *_vita2d_colorWvpParam;
}

namespace gpu {

namespace {

namespace vgs = ps2::gs::vita;
using Vertex = ps2::gpu_vu::Vertex;

void *map(SceKernelMemBlockType type, unsigned bytes, unsigned step) {
    bytes = (bytes + step - 1) & ~(step - 1);
    const SceUID id = sceKernelAllocMemBlock("ps2_gpu", type, bytes, nullptr);
    void *p = nullptr;
    if (id < 0 || sceKernelGetMemBlockBase(id, &p) < 0) return nullptr;
    if (sceGxmMapMemory(p, bytes, SCE_GXM_MEMORY_ATTRIB_READ) < 0) {
        sceKernelFreeMemBlock(id);
        return nullptr;
    }
    return p;
}

struct Program {
    SceGxmVertexProgram *vertex = nullptr;
    SceGxmFragmentProgram *fragment = nullptr;
    const SceGxmProgramParameter *constants = nullptr, *scale = nullptr, *offset = nullptr;
};
Program g_car;
SceGxmVertexProgram *g_plain = nullptr;
std::string g_report;
struct Compiled { const char *name; const SceGxmProgram *program; } g_compiled[4];
int g_compiled_count = 0;
bool g_compiler = false;

void on_message(const char *text, shark_log_level level, int line) {
    char s[200];
    std::snprintf(s, sizeof s, "%s line %d: %s", level == SHARK_LOG_ERROR ? "error" : level == SHARK_LOG_WARNING ? "warning" : "note", line, text);
    note("shader %s", s);
    if (level == SHARK_LOG_ERROR && g_report.size() < 400) g_report += std::string(s) + "\n";
}

const SceGxmProgram *compile(const char *folder, const char *name, const char *source, shark_type type, Shaders &state) {
    std::uint32_t h = 2166136261u;
    for (const char *s = source; *s; ++s) h = (h ^ static_cast<unsigned char>(*s)) * 16777619u;
    char path[160];
    std::snprintf(path, sizeof path, "%s/%s_%08x.gxp", folder, name, static_cast<unsigned>(h));
    if (std::FILE *f = std::fopen(path, "rb")) {
        std::fseek(f, 0, SEEK_END);
        const long size = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        void *program = size > 0 ? memalign(16, static_cast<std::size_t>(size)) : nullptr;
        const bool read = program && std::fread(program, 1, static_cast<std::size_t>(size), f) == static_cast<std::size_t>(size);
        std::fclose(f);
        if (read && sceGxmProgramCheck(static_cast<SceGxmProgram *>(program)) >= 0) return static_cast<SceGxmProgram *>(program);
        std::free(program);
    }
    if (!g_compiler) {
        if (shark_init("ur0:data/libshacccg.suprx") < 0 && shark_init("ur0:data/external/libshacccg.suprx") < 0) {
            state = Shaders::NoCompiler;
            g_report = "libshacccg.suprx not found\n";
            return nullptr;
        }
        shark_install_log_cb(on_message);
        shark_set_warnings_level(SHARK_WARN_HIGH);
        g_compiler = true;
    }
    std::uint32_t size = std::strlen(source);
    const SceGxmProgram *made = shark_compile_shader_extended(source, &size, type, SHARK_OPT_UNSAFE, SHARK_ENABLE, SHARK_DISABLE, SHARK_ENABLE);
    if (!made) {
        state = Shaders::Failed;
        if (g_report.empty()) g_report = std::string(name) + " did not compile\n";
        shark_clear_output();
        return nullptr;
    }
    void *program = memalign(16, size);
    std::memcpy(program, made, size);
    shark_clear_output();
    if (std::FILE *f = std::fopen(path, "wb")) {
        std::fwrite(program, 1, size, f);
        std::fclose(f);
    }
    note("shader %s compiled, %u bytes", name, static_cast<unsigned>(size));
    return static_cast<SceGxmProgram *>(program);
}

int resource(const SceGxmProgram *p, const char *name) {
    const SceGxmProgramParameter *a = sceGxmProgramFindParameterByName(p, name);
    return a ? static_cast<int>(sceGxmProgramParameterGetResourceIndex(a)) : -1;
}

bool link(const SceGxmProgram *vertex, const SceGxmProgram *fragment, Program &to) {
    SceGxmShaderPatcher *const patcher = vita2d_get_shader_patcher();
    SceGxmShaderPatcherId vid, fid;
    if (sceGxmShaderPatcherRegisterProgram(patcher, vertex, &vid) < 0 || sceGxmShaderPatcherRegisterProgram(patcher, fragment, &fid) < 0) return false;
    const struct { const char *name; unsigned offset; SceGxmAttributeFormat format; unsigned count; } wanted[3] = {
        {"position", 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3}, {"normal", 12, SCE_GXM_ATTRIBUTE_FORMAT_S8, 4}, {"paint", 16, SCE_GXM_ATTRIBUTE_FORMAT_U8, 4}};
    SceGxmVertexAttribute attributes[3]{};
    unsigned n = 0;
    for (const auto &w : wanted) {
        const int at = resource(vertex, w.name);
        if (at < 0) continue;
        attributes[n].streamIndex = 0;
        attributes[n].offset = static_cast<unsigned short>(w.offset);
        attributes[n].format = static_cast<unsigned char>(w.format);
        attributes[n].componentCount = static_cast<unsigned char>(w.count);
        attributes[n++].regIndex = static_cast<unsigned short>(at);
    }
    SceGxmVertexStream stream{};
    stream.stride = sizeof(Vertex);
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    int e = sceGxmShaderPatcherCreateVertexProgram(patcher, vid, attributes, n, &stream, 1, &to.vertex);
    if (e < 0) {
        note("vertex program: %08X", static_cast<unsigned>(e));
        return false;
    }
    e = sceGxmShaderPatcherCreateFragmentProgram(patcher, fid, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, nullptr, vertex, &to.fragment);
    if (e < 0) {
        note("fragment program: %08X", static_cast<unsigned>(e));
        return false;
    }
    to.constants = sceGxmProgramFindParameterByName(vertex, "c");
    to.scale = sceGxmProgramFindParameterByName(vertex, "window_scale");
    to.offset = sceGxmProgramFindParameterByName(vertex, "window_offset");
    return to.constants && to.scale && to.offset;
}

void make_plain() {
    SceGxmShaderPatcher *const patcher = vita2d_get_shader_patcher();
    const SceGxmProgram *const program = sceGxmVertexProgramGetProgram(_vita2d_colorVertexProgram);
    SceGxmShaderPatcherId id;
    if (sceGxmShaderPatcherRegisterProgram(patcher, program, &id) < 0) return;
    SceGxmVertexAttribute a[2]{};
    a[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    a[0].componentCount = 3;
    a[0].regIndex = static_cast<unsigned short>(resource(program, "aPosition"));
    a[1].offset = 16;
    a[1].format = SCE_GXM_ATTRIBUTE_FORMAT_U8N;
    a[1].componentCount = 4;
    a[1].regIndex = static_cast<unsigned short>(resource(program, "aColor"));
    SceGxmVertexStream stream{};
    stream.stride = sizeof(Vertex);
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    const int e = sceGxmShaderPatcherCreateVertexProgram(patcher, id, a, 2, &stream, 1, &g_plain);
    if (e < 0) note("plain vertex program: %08X", static_cast<unsigned>(e));
}

void plain_matrix(const float *c, const float window[2][4], float *m) {
    for (int k = 0; k < 4; ++k) {
        for (int j = 0; j < 3; ++j) m[k * 4 + j] = (c[k * 4 + j] * c[16 + j] + c[k * 4 + 3] * c[20 + j]) * window[0][j] + c[k * 4 + 3] * window[1][j];
        m[k * 4 + 3] = c[k * 4 + 3];
    }
}

}

void *shared_memory(unsigned bytes) { return map(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, bytes, 64 * 1024); }

void *video_memory(std::uint32_t bytes) {
    void *p = map(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, bytes, 256 * 1024);
    return p ? p : shared_memory(bytes);
}

Shaders make_shaders(const char *folder) {
    make_plain();
    Shaders state = Shaders::Ready;
    const SceGxmProgram *vertex = compile(folder, "car_v", kVertex_car, SHARK_VERTEX_SHADER, state);
    const SceGxmProgram *fragment = vertex ? compile(folder, "color_f", kFragment_color, SHARK_FRAGMENT_SHADER, state) : nullptr;
    if (g_compiler) shark_end();
    if (vertex) g_compiled[g_compiled_count++] = {"car_v", vertex};
    if (fragment) g_compiled[g_compiled_count++] = {"color_f", fragment};
    if (!vertex || !fragment) return state;
    if (!link(vertex, fragment, g_car)) {
        g_report += "the compiled shaders could not be linked\n";
        g_car = Program{};
        return Shaders::Failed;
    }
    return Shaders::Ready;
}

const std::string &shader_report() { return g_report; }

void dump_shaders(std::FILE *f) {
    for (int i = 0; i < g_compiled_count; ++i) {
        const unsigned size = sceGxmProgramGetSize(g_compiled[i].program);
        const auto *bytes = reinterpret_cast<const unsigned char *>(g_compiled[i].program);
        std::fprintf(f, "\nshader %s %u\n", g_compiled[i].name, size);
        for (unsigned k = 0; k < size; ++k) std::fprintf(f, "%02x%s", bytes[k], k % 48 == 47 || k + 1 == size ? "\n" : "");
    }
}

void draw(const vgs::Frame &f) {
    SceGxmContext *const gxm = vita2d_get_context();
    sceGxmSetCullMode(gxm, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthWriteEnable(gxm, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthWriteEnable(gxm, SCE_GXM_DEPTH_WRITE_ENABLED);
    enum { Nothing, Points, Runs } bound = Nothing;
    int depth = -1;
    std::uint32_t constants = ~0u, chunk = ~0u;
    const float *window = nullptr;
    const bool lit = g_car.vertex;
    for (const vgs::Batch &b : f.batches) {
        if (!b.indices) continue;
        if (depth != (b.depth_always ? 1 : 0)) {
            depth = b.depth_always ? 1 : 0;
            const SceGxmDepthFunc func = b.depth_always ? SCE_GXM_DEPTH_FUNC_ALWAYS : SCE_GXM_DEPTH_FUNC_LESS_EQUAL;
            sceGxmSetFrontDepthFunc(gxm, func);
            sceGxmSetBackDepthFunc(gxm, func);
        }
        if (!b.shape) {
            if (bound != Points) {
                bound = Points;
                sceGxmSetVertexProgram(gxm, _vita2d_colorVertexProgram);
                sceGxmSetFragmentProgram(gxm, _vita2d_colorFragmentProgram);
                void *uniforms = nullptr;
                sceGxmReserveVertexDefaultUniformBuffer(gxm, &uniforms);
                static const float matrix[16] = {2.0f / 960.0f, 0, 0, 0, 0, -2.0f / 544.0f, 0, 0, 0, 0, 1.9996f, 0, -1.0f, 1.0f, -0.9998f, 1.0f};
                sceGxmSetUniformDataF(uniforms, _vita2d_colorWvpParam, 0, 16, matrix);
            }
            sceGxmSetVertexStream(gxm, 0, f.points + b.first_point);
            sceGxmDraw(gxm, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, f.indices + b.first_index, b.indices);
            continue;
        }
        if (!lit && !g_plain) continue;
        if (bound != Runs) {
            bound = Runs;
            constants = chunk = ~0u;
            sceGxmSetVertexProgram(gxm, lit ? g_car.vertex : g_plain);
            sceGxmSetFragmentProgram(gxm, lit ? g_car.fragment : _vita2d_colorFragmentProgram);
        }
        if (constants != b.constants || !window || std::memcmp(window, b.window, sizeof b.window) != 0) {
            constants = b.constants;
            window = &b.window[0][0];
            const float *c = f.constants.data() + b.constants;
            void *uniforms = nullptr;
            sceGxmReserveVertexDefaultUniformBuffer(gxm, &uniforms);
            if (lit) {
                sceGxmSetUniformDataF(uniforms, g_car.constants, 0, b.shape->constants * 4, c);
                sceGxmSetUniformDataF(uniforms, g_car.scale, 0, 4, b.window[0]);
                sceGxmSetUniformDataF(uniforms, g_car.offset, 0, 4, b.window[1]);
            } else {
                float m[16];
                plain_matrix(c, b.window, m);
                sceGxmSetUniformDataF(uniforms, _vita2d_colorWvpParam, 0, 16, m);
            }
        }
        const ps2::gpu_vu::Chunk &k = ps2::gpu_vu::chunk(b.chunk);
        if (chunk != b.chunk) {
            chunk = b.chunk;
            sceGxmSetVertexStream(gxm, 0, k.vertices);
        }
        sceGxmDraw(gxm, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, k.indices + b.first_index, b.indices);
    }
    sceGxmSetFrontDepthFunc(gxm, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetBackDepthFunc(gxm, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(gxm, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(gxm, SCE_GXM_DEPTH_WRITE_DISABLED);
}

}
