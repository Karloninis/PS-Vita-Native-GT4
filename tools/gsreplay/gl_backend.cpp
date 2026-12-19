#include "gl_backend.hpp"
#include "gs/fast_shaders.hpp"

#include <utility>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>

namespace ps2::gs::strips { extern std::uint32_t *g_owner; }
using namespace ps2::gs::fast;

namespace {

bool g_exactly = std::getenv("PS2_NO_QUICK");

GLuint compile(GLenum kind, const std::string &text) {
    const GLuint s = glCreateShader(kind);
    const char *p = text.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint good = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &good);
    if (!good) {
        char log[4096];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        std::fprintf(stderr, "%s\n%s\n", text.c_str(), log);
        std::exit(1);
    }
    return s;
}

std::string pixel_text(PixelKey k, Quick quick) {
    std::string t = "#version 320 es\n";
    const bool unit = quick.on && k.unit && k.blend;
    if (k.blend) k.unit = 0;
    if (k.reads_target()) t += "#extension GL_EXT_shader_framebuffer_fetch : require\n";
    t += R"(precision highp float;
#define float2 vec2
#define float3 vec3
#define float4 vec4
#define half float
#define half3 vec3
#define half4 vec4
#define lerp mix
#define saturate(x) clamp(x, 0.0, 1.0)
#define tex2D texture
#define tex2Dproj textureProj
uniform sampler2D image, table; uniform float4 limits, test, fog, window, bits, places[16];
)";
    t += quick.on ? "in float3 tc; in float4 shade; in float4 mist;\n" : "in float4 tc; in float4 color;\n";
    t += "layout(location = 0) ";
    t += k.reads_target() ? "inout" : "out";
    t += " float4 result;\nvoid main() {\n";
    if (k.scissor) t += "    if (gl_FragCoord.x < window.x || gl_FragCoord.y < window.y || gl_FragCoord.x > window.z || gl_FragCoord.y > window.w) discard;\n";
    if (k.lines) t += k.lines == 2 ? "    if (fract(gl_FragCoord.y * 0.5) < 0.5) discard;\n" : "    if (fract(gl_FragCoord.y * 0.5) > 0.5) discard;\n";
    if (k.shine()) t += "    float2 spot = gl_FragCoord.xy;\n";
    if (k.reads_target()) t += "    half4 last = result;\n";
    if (k.shine()) return t + pixel_body(k, quick) + "    result = half4(floor(saturate(c.rgb) * 255.0 + 0.5) / 255.0 * (1.0 - last.a) + last.rgb, 1.0);\n}\n";
    if (unit) {
        PixelKey plain = k;
        plain.blend = 0;
        t += pixel_body(plain, quick);
        if (k.c == 3) return t + "    result = saturate(half4(saturate(c.rgb * c.a - 0.0019) + last.rgb, c.a));\n}\n";
        t += "    c = saturate(c);\n";
        const unsigned way = k.a << 4 | k.b << 2 | k.d;
        t += way == 5 ? "    c.rgb = c.rgb * c.a + last.rgb * (1.0 - c.a);\n" : way == 16 ? "    c.rgb = c.rgb * (1.0 - c.a) + last.rgb * c.a;\n" : way == 9 ? "    c.rgb = c.rgb * c.a + last.rgb;\n" : way == 26 ? "    c.rgb = last.rgb * c.a;\n" : way == 33 ? "    c.rgb = last.rgb - c.rgb * c.a;\n" : way == 10 ? "    c.rgb = c.rgb * c.a;\n" : way == 24 ? "    c.rgb = c.rgb + last.rgb * c.a;\n" : "    c.rgb = half3(1.0, 0.0, 1.0);\n";
        return t + "    result = saturate(c);\n}\n";
    }
    return t + pixel_body(k, quick) + "    result = c;\n}\n";
}

struct Program {
    GLuint id;
    GLint scale, offset, map, limits, test, fog, window, bits, how, mistiness;
    GLint view[9];
};

struct Image {
    GLuint texture = 0, frame = 0;
    std::uint32_t width = 0, height = 0, lines = 0;
    bool depth = false, target = false;
    unsigned sizes = 1;
    Format format = Format::Rgba8;
    std::vector<std::uint8_t> pixels;
    std::map<std::pair<const std::uint32_t *, std::uint64_t>, GLuint> colored;
};

struct Gl : Backend {
    Shown *shown;
    EGLDisplay display;
    EGLContext context;
    GLuint vbo, ibo, vao, tone_texture;
    std::vector<GpuVertex> v;
    std::vector<std::uint16_t> i;
    std::vector<GpuVertex> v_before;
    std::vector<std::uint16_t> i_before;
    std::size_t v_used = 0, i_used = 0;
    std::map<Handle, Image> images;
    Handle next = 1;
    std::unordered_map<std::uint64_t, Program> programs;
    Handle color = 0, depth = 0;
    std::map<std::pair<Handle, Handle>, GLuint> frames;

    explicit Gl(Shown *s) : shown(s), v(400000), i(1200000) {
        const auto get = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
        display = get(EGL_PLATFORM_SURFACELESS_MESA, reinterpret_cast<void *>(EGL_DEFAULT_DISPLAY), nullptr);
        eglInitialize(display, nullptr, nullptr);
        eglBindAPI(EGL_OPENGL_ES_API);
        const EGLint ca[] = {EGL_SURFACE_TYPE, 0, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
        EGLConfig c = nullptr;
        EGLint n = 0;
        eglChooseConfig(display, ca, &c, 1, &n);
        if (!n) c = nullptr;
        const EGLint xa[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        context = eglCreateContext(display, c, EGL_NO_CONTEXT, xa);
        if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) std::fprintf(stderr, "no OpenGL context (%X, %d configurations)\n", eglGetError(), n);
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenBuffers(1, &vbo);
        glGenBuffers(1, &ibo);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
        glGenTextures(1, &tone_texture);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int a = 0; a < 5; ++a) glEnableVertexAttribArray(static_cast<GLuint>(a));
        glDisable(GL_CULL_FACE);
        glDisable(GL_DITHER);
        const auto clip = reinterpret_cast<PFNGLCLIPCONTROLEXTPROC>(eglGetProcAddress("glClipControlEXT"));
        clip(GL_LOWER_LEFT_EXT, GL_ZERO_TO_ONE_EXT);
    }

    GpuVertex *vertices(std::uint32_t count, std::uint32_t &first) override {
        if (v_used + count > v.size()) return nullptr;
        first = static_cast<std::uint32_t>(v_used);
        v_used += count;
        return v.data() + first;
    }
    std::uint16_t *indices(std::uint32_t count, std::uint32_t &first) override {
        if (i_used + count > i.size()) return nullptr;
        first = static_cast<std::uint32_t>(i_used);
        i_used += count;
        return i.data() + first;
    }
    static GLuint plain(std::uint32_t w, std::uint32_t h, GLenum inside, GLenum format, GLenum type, const void *p) {
        GLuint t;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(inside), static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, format, type, p);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        return t;
    }
    Handle texture(Format format, std::uint32_t w, std::uint32_t h, const void *pixels, std::uint32_t stride, bool far) override {
        Image m;
        m.width = w;
        m.height = h;
        m.format = format;
        if (far && format != Format::Rgba8 && w >= 8 && h >= 8 && !(w & (w - 1)) && !(h & (h - 1)) && !std::getenv("PS2_NO_MIPS")) m.sizes = static_cast<unsigned>(std::bit_width(std::min(w, h))) - 3;
        const std::uint32_t row = format == Format::Rgba8 ? w * 4 : format == Format::Index8 ? w : (w + 1) / 2;
        m.pixels.resize(static_cast<std::size_t>(row) * h);
        for (std::uint32_t y = 0; y < h; ++y) std::memcpy(&m.pixels[static_cast<std::size_t>(y) * row], static_cast<const std::uint8_t *>(pixels) + static_cast<std::size_t>(y) * stride, row);
        if (format == Format::Rgba8) m.texture = plain(w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, m.pixels.data());
        images[next] = std::move(m);
        return next++;
    }
    std::vector<std::uint8_t> film_memory;
    struct Film { Handle handle = 0; std::uint32_t serial = 0, height = 0; };
    std::map<const std::uint8_t *, Film> films;
    ps2::ipu::film::Room film_room() override {
        film_memory.resize(6 * 640 * 448 * 4);
        return {film_memory.data(), 6, 640 * 448 * 4};
    }
    Handle film(const std::uint8_t *pixels, std::uint32_t serial, std::uint32_t w, std::uint32_t h) override {
        Film &f = films[pixels];
        if (f.serial != serial || f.height != h) {
            if (f.handle) free_texture(f.handle, true);
            f = {texture(Format::Rgba8, w, h, pixels, w * 4, false), serial, h};
        }
        return f.handle;
    }
    std::uint32_t *palette(std::uint32_t colors, const std::uint32_t *rgba) override {
        auto *p = new std::uint32_t[colors];
        std::memcpy(p, rgba, colors * 4);
        return p;
    }
    void free_texture(Handle h, bool) override {
        Image &m = images[h];
        if (m.texture) glDeleteTextures(1, &m.texture);
        for (auto &[k, t] : m.colored) glDeleteTextures(1, &t);
        images.erase(h);
    }
    void free_palette(std::uint32_t *p, std::uint32_t) override {
        for (auto &[h, m] : images) std::erase_if(m.colored, [&](auto &e) { return e.first.first >= p && e.first.first < p + 256 ? (glDeleteTextures(1, &e.second), true) : false; });
        delete[] p;
    }
    Handle target(std::uint32_t w, std::uint32_t h, bool is_depth, std::uint32_t lines) override {
        Image m;
        m.width = w;
        m.height = h;
        m.lines = lines;
        m.depth = is_depth;
        m.target = true;
        m.texture = is_depth ? plain(w, lines, GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr) : plain(w, lines, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        images[next] = std::move(m);
        if (!is_depth) {
            bind_one(next, 0);
            glDisable(GL_SCISSOR_TEST);
            glColorMask(1, 1, 1, 1);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        return next++;
    }
    void free_target(Handle h) override {
        std::erase_if(frames, [&](auto &e) { return e.first.first == h || e.first.second == h ? (glDeleteFramebuffers(1, &e.second), true) : false; });
        glDeleteTextures(1, &images[h].texture);
        images.erase(h);
    }
    struct Spot { std::uint32_t room, row, w, h; Handle handle; };
    std::vector<Spot> places;
    std::map<std::pair<std::uint32_t, std::uint32_t>, Handle> own_depths;
    std::uint32_t span[3] = {};
    Handle part(std::uint32_t room, std::uint32_t row, std::uint32_t w, std::uint32_t h) override {
        for (const Spot &p : places)
            if (p.room == room && p.row == row && p.w == w && p.h == h) return p.handle;
        const Handle c = color, d = depth;
        places.push_back({room, row, w, h, target(w, h, false, h)});
        if (c) bind_one(c, d);
        return places.back().handle;
    }
    void together(std::uint32_t room, std::uint32_t row, std::uint32_t rows, bool) override {
        span[0] = room, span[1] = row, span[2] = rows;
        if (std::getenv("PS2_COUNT_SCENES")) std::fprintf(stderr, "[scene] room %u rows %u..%u\n", room, row, row + rows);
    }
    struct Kept {
        Draw draw;
        View view;
    };
    std::vector<std::unique_ptr<Kept>> scene;
    int replay = 0;
    int hidden_every = -1;
    std::FILE *hidden_file = nullptr;
    std::vector<std::uint32_t> owner;
    Handle replay_color = 0, replay_depth = 0;
    bool measuring() {
        if (hidden_every < 0) {
            hidden_every = 0;
            if (const char *const s = std::getenv("PS2_HIDDEN")) {
                char *end = nullptr;
                hidden_every = static_cast<int>(std::strtol(s, &end, 10));
                hidden_file = std::fopen(end + 1, "w");
            }
        }
        return hidden_every && pictures % hidden_every == hidden_every - 1;
    }
    std::uint32_t count(const Draw &d) {
        if (!counter) glGenBuffers(1, &counter);
        const std::uint32_t none[2] = {};
        glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 0, counter);
        glBufferData(GL_ATOMIC_COUNTER_BUFFER, 8, none, GL_DYNAMIC_READ);
        counting = true;
        draw_one(d);
        counting = false;
        std::uint32_t n[2] = {};
        if (const void *const m = glMapBufferRange(GL_ATOMIC_COUNTER_BUFFER, 0, 8, GL_MAP_READ_BIT)) std::memcpy(n, m, 8);
        glUnmapBuffer(GL_ATOMIC_COUNTER_BUFFER);
        return n[1];
    }
    char nothing(const Draw &d) {
        const View &e = *d.view;
        const std::size_t each = kFormBytes[static_cast<int>(e.form)];
        float least[2] = {1e9f, 1e9f}, most[2] = {-1e9f, -1e9f};
        bool behind = false, before = false;
        for (std::uint32_t n = 0; n < d.indices; ++n) {
            const std::uint8_t *const at = model_memory.data() + (d.first_vertex + strip_indices[d.first_index + n]) * each;
            float q[3];
            if (e.form == Form::Small) {
                std::int16_t w[3];
                std::memcpy(w, at, 6);
                for (int k = 0; k < 3; ++k) q[k] = w[k];
            } else std::memcpy(q, at, 12);
            float c[4];
            for (int k = 0; k < 4; ++k) c[k] = e.matrix[0][k] * q[0] + e.matrix[1][k] * q[1] + e.matrix[2][k] * q[2] + e.matrix[3][k];
            if (c[3] <= 0) { behind = true; continue; }
            before = true;
            for (int k = 0; k < 2; ++k) {
                const float v = (c[k] / c[3] * e.scale[k] + e.base[k]) * 16.0f * d.scale[k] + d.offset[k] + 0.5f;
                least[k] = std::min(least[k], v), most[k] = std::max(most[k], v);
            }
        }
        if (!before) return 'B';
        if (behind) return 'A';
        if (most[0] < d.scissor[0] || most[1] < d.scissor[1] || least[0] > d.scissor[2] || least[1] > d.scissor[3]) return 'O';
        if (std::ceil(least[0] - 0.5f) > std::floor(most[0] - 0.5f) || std::ceil(least[1] - 0.5f) > std::floor(most[1] - 0.5f)) return 'S';
        return most[0] - least[0] < 3 && most[1] - least[1] < 3 ? 's' : 'A';
    }
    void measure() {
        std::vector<std::unique_ptr<Kept>> all;
        all.swap(scene);
        std::size_t models = 0;
        for (const auto &k : all) models += k->draw.view != nullptr;
        if (models < 20) return;
        const Handle c = color, d = depth;
        const Image &m = images[c];
        if (!replay_color) replay_color = target(m.width, m.height, false, m.lines), replay_depth = target(m.width, m.height, true, m.lines);
        const auto clears = [](const Draw &x) { return !x.view && x.depth == Depth::Always && x.depth_write; };
        int part = 0;
        for (std::size_t from = 0; from < all.size();) {
            std::size_t to = from, met = 0;
            for (; to < all.size() && !(met && clears(all[to]->draw)); ++to) met += all[to]->draw.view != nullptr;
            bind_one(replay_color, replay_depth);
            glDepthMask(1);
            glDisable(GL_SCISSOR_TEST);
            glClearDepthf(0.0f);
            glClear(GL_DEPTH_BUFFER_BIT);
            replay = 1;
            for (std::size_t k = from; k < to; ++k) draw_one(all[k]->draw);
            for (std::size_t k = from; k < to; ++k) {
                const Draw &x = all[k]->draw;
                if (!x.view) continue;
                for (std::uint32_t a = x.first_index, b = a, end = a + x.indices; a < end; a = b) {
                    while (b < end && owner[2 * b + 1] == owner[2 * a + 1]) ++b;
                    Draw one = x;
                    one.first_index = a, one.indices = b - a;
                    replay = 2;
                    const std::uint32_t seen = count(one);
                    replay = 3;
                    const std::uint32_t alone = seen ? seen : count(one);
                    char why = '-';
                    if (!alone) {
                        replay = 4;
                        why = count(one) ? 'T' : nothing(one);
                    }
                    std::fprintf(hidden_file, "%d %d %d %d %u %u %u %u %08X %d %u %c\n", pictures, part, static_cast<int>(x.view->look), static_cast<int>(x.view->form), owner[2 * a] * kFormBytes[static_cast<int>(x.view->form)], (b - a) / 3, seen, alone, x.pixel.bits, x.depth_write, owner[2 * a + 1], why);
                }
            }
            replay = 0;
            ++part;
            from = to;
        }
        std::fflush(hidden_file);
        bind_one(c, d);
    }
    void bind(Handle c, Handle d, unsigned how) override {
        if (!scene.empty()) measure();
        for (const Spot &p : places)
            if (p.handle == c) {
                if (!(how & kOwn)) break;
                if (p.room != span[0] || p.row < span[1] || p.row + p.h > span[1] + span[2]) std::fprintf(stderr, "[gl] a place outside of what is drawn together: room %u row %u\n", p.room, p.row);
                for (const Spot &o : places)
                    if (o.handle != c && o.room == p.room && o.row < p.row + p.h && p.row < o.row + o.h) {
                        bind_one(o.handle, 0);
                        glDisable(GL_SCISSOR_TEST);
                        glColorMask(1, 1, 1, 1);
                        glClearColor(1, 0, 1, 1);
                        glClear(GL_COLOR_BUFFER_BIT);
                    }
                if (how & kOwn) {
                    Handle &own = own_depths[{p.w, p.h}];
                    if (!own) own = target(p.w, p.h, true, p.h);
                    d = own;
                }
                break;
            }
        bind_one(c, d);
        if (d && (how & kNew)) {
            glDepthMask(1);
            glDisable(GL_SCISSOR_TEST);
            glClearDepthf(0.7f);
            glClear(GL_DEPTH_BUFFER_BIT);
        }
        if (std::getenv("PS2_COUNT_SCENES")) std::fprintf(stderr, "[scene] %u %ux%u with %u\n", c, images[c].width, images[c].height, d);
    }
    void bind_one(Handle c, Handle d) {
        color = c;
        depth = d;
        GLuint &f = frames[{c, d}];
        if (!f) {
            glGenFramebuffers(1, &f);
            glBindFramebuffer(GL_FRAMEBUFFER, f);
            if (c) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, images[c].texture, 0);
            if (d) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, images[d].texture, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) std::fprintf(stderr, "frame buffer incomplete: %ux%u / %u\n", images[c].width, images[c].height, d);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, f);
        glViewport(0, 0, static_cast<GLsizei>(images[c].width), static_cast<GLsizei>(images[c].lines));
    }
    Program &program(PixelKey k, const View *model, const Quick &quick) {
        auto [it, fresh] = (counting ? counters : programs).try_emplace(static_cast<std::uint64_t>((model ? 1 + static_cast<int>(model->look) : 0) | quick.bits() << 8) << 32 | k.bits);
        Program &p = it->second;
        if (!fresh) return p;
        if (const char *list = std::getenv("PS2_FAST_KEYS"))
            if (std::FILE *f = std::fopen(list, "ab")) std::fprintf(f, "%08X %u\n", k.bits, quick.bits()), std::fclose(f);
        p.id = glCreateProgram();
        glAttachShader(p.id, compile(GL_VERTEX_SHADER, model ? model_text(Language::Glsl, model->look, quick.on) : vertex_text(Language::Glsl, quick.on)));
        std::string text = pixel_text(k, quick);
        if (counting) {
            const std::size_t main = text.find("void main()"), open = text.find('{', main), close = text.rfind('}');
            text.insert(close, "atomicCounterIncrement(kept);\n");
            text.insert(open + 1, "\natomicCounterIncrement(seen);\n");
            text.insert(main, "layout(early_fragment_tests) in;\nlayout(binding = 0, offset = 0) uniform atomic_uint seen;\nlayout(binding = 0, offset = 4) uniform atomic_uint kept;\n");
        }
        glAttachShader(p.id, compile(GL_FRAGMENT_SHADER, text));
        glLinkProgram(p.id);
        GLint good = 0;
        glGetProgramiv(p.id, GL_LINK_STATUS, &good);
        if (!good) std::fprintf(stderr, "link failed\n"), std::exit(1);
        p.scale = glGetUniformLocation(p.id, "scale");
        p.offset = glGetUniformLocation(p.id, "offset");
        p.map = glGetUniformLocation(p.id, "map");
        p.limits = glGetUniformLocation(p.id, "limits");
        p.test = glGetUniformLocation(p.id, "test");
        p.fog = glGetUniformLocation(p.id, "fog");
        p.window = glGetUniformLocation(p.id, "window");
        p.bits = glGetUniformLocation(p.id, "bits");
        p.how = glGetUniformLocation(p.id, "how");
        p.mistiness = glGetUniformLocation(p.id, "mistiness");
        static const char *const names[9] = {"across", "down", "ahead", "from", "size", "base", "fine", "power", "light"};
        for (int n = 0; n < 9; ++n) p.view[n] = glGetUniformLocation(p.id, names[n]);
        return p;
    }
    GLuint shade(Image &m, const std::uint32_t *colors) {
        if (m.texture) return m.texture;
        GLuint &t = m.colored[{colors, 0}];
        if (t) return t;
        std::vector<std::uint32_t> p(static_cast<std::size_t>(m.width) * m.height);
        for (std::size_t n = 0; n < p.size(); ++n) p[n] = colors[m.format == Format::Index8 ? m.pixels[n] : (m.pixels[n / 2] >> ((n & 1) * 4)) & 15u];
        t = plain(m.width, m.height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
        for (unsigned k = 1; k < m.sizes; ++k) {
            const std::uint32_t w = m.width >> k, h = m.height >> k;
            std::vector<std::uint32_t> small(static_cast<std::size_t>(w) * h);
            for (std::uint32_t y = 0; y < h; ++y)
                for (std::uint32_t x = 0; x < w; ++x) small[y * w + x] = p[static_cast<std::size_t>(y << k) * m.width + (x << k)];
            glTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(k), GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA, GL_UNSIGNED_BYTE, small.data());
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(m.sizes) - 1);
        return t;
    }
    void tone(const std::uint32_t *rgb) override {
        if (static const bool tell = std::getenv("PS2_TONE_LOG"); tell) {
            static std::uint32_t last[256] = {1};
            if (std::memcmp(last, rgb, sizeof last)) {
                std::memcpy(last, rgb, sizeof last);
                std::fprintf(stderr, "[tone]");
                for (int n = 0; n < 256; ++n) std::fprintf(stderr, " %06X", rgb[n] & 0xFFFFFFu);
                std::fprintf(stderr, "\n");
            }
        }
        if (std::getenv("PS2_SAY_TONE")) {
            std::fprintf(stderr, "[tone] picture %d:", pictures);
            for (int k = 0; k < 256; k += 15) std::fprintf(stderr, " %d:%06X", k, rgb[k] & 0xFFFFFFu);
            std::fprintf(stderr, "\n");
        }
        glBindTexture(GL_TEXTURE_2D, tone_texture);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgb);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    struct Counted { std::uint64_t draws = 0, triangles = 0, seen = 0, kept = 0; };
    std::map<std::string, Counted> counted;
    std::unordered_map<std::uint64_t, Program> counters;
    GLuint counter = 0;
    int pictures = 0;
    bool counting = false;
    std::vector<Handle> large_at;
    std::map<std::pair<int, std::string>, std::uint64_t> by_kind;
    std::map<int, unsigned> draws_of;
    std::map<std::string, std::uint64_t> programs_of;
    void say_kinds() {
        if (large_at.empty()) return;
        std::fprintf(stderr, "[kinds] %d", pictures);
        for (int n = 1; n <= static_cast<int>(large_at.size()) && n <= 4; ++n) {
            std::fprintf(stderr, " | %u draws", draws_of[n]);
            for (const char *const kind : {"opaque", "test", "unit", "PROGRAM"}) std::fprintf(stderr, " %s %.0f", kind, static_cast<double>(by_kind[{n, kind}]) / 1e3);
        }
        std::vector<std::pair<std::uint64_t, std::string>> most;
        for (const auto &[name, seen] : programs_of) most.push_back({seen, name});
        std::sort(most.rbegin(), most.rend());
        for (std::size_t n = 0; n < most.size() && n < 4; ++n) if (most[n].first > 20000) std::fprintf(stderr, "\n[kinds]      %.0f K %s", static_cast<double>(most[n].first) / 1e3, most[n].second.c_str());
        std::fprintf(stderr, "\n");
        large_at.clear(), by_kind.clear(), draws_of.clear(), programs_of.clear();
    }
    std::vector<std::uint32_t> skip;
    bool skipping(const Draw &d) {
        static const bool on = [this] {
            const char *const s = std::getenv("PS2_HIDDEN_SKIP");
            std::FILE *const f = s ? std::fopen(s, "r") : nullptr;
            if (!f) return false;
            std::uint32_t n[11];
            while (std::fscanf(f, "%u %u %u %u %u %u %u %u %X %u %u %*c", &n[0], &n[1], &n[2], &n[3], &n[4], &n[5], &n[6], &n[7], &n[8], &n[9], &n[10]) == 11)
                if (!n[6]) skip.push_back(n[10]);
            std::fclose(f);
            std::sort(skip.begin(), skip.end());
            return true;
        }();
        if (!on || !d.view || images[color].width < 512) return false;
        for (std::uint32_t a = d.first_index, b = a, end = a + d.indices; a < end; a = b) {
            while (b < end && owner[2 * b + 1] == owner[2 * a + 1]) ++b;
            if (std::binary_search(skip.begin(), skip.end(), owner[2 * a + 1])) continue;
            Draw one = d;
            one.first_index = a, one.indices = b - a;
            draw_one(one);
        }
        return true;
    }
    void draw(const Draw &d) override {
        if (skipping(d)) return;
        if (depth && images[color].width >= 512 && measuring()) {
            scene.push_back(std::make_unique<Kept>(Kept{d, d.view ? *d.view : View{}}));
            if (d.view) scene.back()->draw.view = &scene.back()->view;
        }
        if ((d.texture && !images.count(d.texture)) || (d.other && !images.count(d.other))) std::fprintf(stderr, "[gl] picture %d: a draw with a texture that does not exist: %08X %08X, %08X\n", pictures, d.texture, d.other, d.pixel.bits);
        static const int at = std::getenv("PS2_COUNT_PIXELS") ? std::atoi(std::getenv("PS2_COUNT_PIXELS")) : -1;
        static const int every = std::getenv("PS2_COUNT_EVERY") ? std::atoi(std::getenv("PS2_COUNT_EVERY")) : 0;
        if ((at >= 0 && pictures == at) || (every > 0 && pictures % every == 0)) {
            if (!counter) glGenBuffers(1, &counter);
            const std::uint32_t none[2] = {};
            glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 0, counter);
            glBufferData(GL_ATOMIC_COUNTER_BUFFER, 8, none, GL_DYNAMIC_READ);
            counting = true;
            draw_one(d);
            counting = false;
            std::uint32_t n[2] = {};
            if (const void *const m = glMapBufferRange(GL_ATOMIC_COUNTER_BUFFER, 0, 8, GL_MAP_READ_BIT)) std::memcpy(n, m, 8);
            glUnmapBuffer(GL_ATOMIC_COUNTER_BUFFER);
            const PixelKey k = d.pixel;
            int most = 0, least = 255;
            if (d.palette) for (int e = 0; e < (images[d.texture].format == Format::Index8 ? 256 : 16); ++e) most = std::max<int>(most, d.palette[e] >> 24), least = std::min<int>(least, d.palette[e] >> 24);
            char name[256];
            std::snprintf(name, sizeof name, "%4ux%-4u %s%s%s fn%u tcc%u%s%s%s%s blend %s%u%u%u%u fix %.2f test %u [%.2f..%.2f] date %u wr %u%u bits %u lines %u  tex alpha %d..%d depth %d%s%s va %u..%u", images[color].width, images[color].height, d.view ? "model" : d.stream ? "strip" : "shape", k.texture ? " tex" : "    ", d.linear ? " lin" : "    ", k.function,
                          k.texture_alpha, k.clamp ? " clamp" : "", k.fog ? " fog" : "", k.scissor ? " window" : "", k.tone ? " tone" : k.own ? " own" : k.straight ? " straight" : "", k.unit ? "unit " : k.blend ? "" : "no ", k.a, k.b, k.c, k.d, d.fix, k.alpha_test, d.alpha_low, d.alpha_high, k.date, k.write_rgb, k.write_a, k.alpha_bits, k.lines, least, most, static_cast<int>(d.depth), d.depth_write ? "w" : "", d.covers ? " COVERS" : "", d.alpha_least, d.alpha_most);
            if (every > 0 && images[color].width >= 512) {
                const bool nopix = !k.write_rgb && !k.write_a, program = (k.blend && !k.unit) || k.own, unit = k.blend && k.unit;
                const char *const kind = nopix && !k.alpha_test ? "depth" : program ? "PROGRAM" : k.alpha_test ? "test" : unit ? "unit" : "opaque";
                if (large_at.empty() || large_at.back() != color) large_at.push_back(color);
                by_kind[{static_cast<int>(large_at.size()), kind}] += n[0];
                draws_of[static_cast<int>(large_at.size())] += 1;
                if (program) programs_of[name] += n[0];
            }
            Counted &c = counted[name];
            ++c.draws, c.triangles += d.indices / 3, c.seen += n[0], c.kept += n[1];
            static const bool order = std::getenv("PS2_COUNT_ORDER") != nullptr;
            if (order) {
                static std::string last;
                static Counted run;
                char here[320];
                std::snprintf(here, sizeof here, "to %u/%u from %u %s", color, depth, k.own ? 9999 : k.texture ? d.texture : 0, name);
                if (last != here) {
                    if (run.draws) std::fprintf(stderr, "[order] %7.1f K %3llu draws %5llu tri: %s\n", run.seen / 1e3, static_cast<unsigned long long>(run.draws), static_cast<unsigned long long>(run.triangles), last.c_str());
                    last = here, run = Counted{};
                }
                ++run.draws, run.triangles += d.indices / 3, run.seen += n[0];
            }
        }
        draw_one(d);
        probe(d);
        probe_window(d);
        save_textures(d);
    }
    void save_textures(const Draw &d) {
        static const char *const spec = std::getenv("PS2_SAVE_TEXTURES");
        if (!spec || pictures != std::atoi(spec) || !images.count(d.texture)) return;
        const Image &m = images[d.texture];
        if (m.pixels.empty() || (m.format != Format::Rgba8 && !d.palette)) return;
        static std::map<std::pair<Handle, const void *>, bool> known;
        if (std::exchange(known[{d.texture, d.palette}], true)) return;
        const std::string name = std::string(std::strchr(spec, ':') + 1) + std::to_string(known.size()) + "_" + std::to_string(d.texture) + ".pam";
        std::FILE *const f = std::fopen(name.c_str(), "wb");
        if (!f) return;
        std::fprintf(f, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", m.width, m.height);
        for (std::uint32_t y = 0; y < m.height; ++y)
            for (std::uint32_t x = 0; x < m.width; ++x) {
                std::uint32_t c = 0;
                if (m.format == Format::Rgba8) std::memcpy(&c, &m.pixels[(static_cast<std::size_t>(y) * m.width + x) * 4], 4);
                else if (m.format == Format::Index8) c = d.palette[m.pixels[static_cast<std::size_t>(y) * m.width + x]];
                else c = d.palette[m.pixels[static_cast<std::size_t>(y) * ((m.width + 1) / 2) + x / 2] >> (x & 1) * 4 & 15u];
                std::fwrite(&c, 1, 4, f);
            }
        std::fclose(f);
    }
    void probe_window(const Draw &d) {
        static const char *const spec = std::getenv("PS2_PROBE_WINDOW");
        static int when = -1, x = 0, y = 0, w = 0, h = 0;
        if (!spec) return;
        if (when < 0 && std::sscanf(spec, "%d:%d,%d,%d,%d", &when, &x, &y, &w, &h) != 5) when = 1 << 30;
        if (pictures != when || images[color].width < 512) return;
        static std::map<Handle, std::vector<std::uint32_t>> was;
        static std::uint32_t number = 0;
        ++number;
        std::vector<std::uint32_t> now(static_cast<std::size_t>(w) * h);
        glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, now.data());
        auto &before = was[color];
        if (before.empty()) before.resize(now.size());
        std::uint32_t changed = 0, sum[4] = {};
        for (std::size_t k = 0; k < now.size(); ++k)
            if (now[k] != before[k]) {
                ++changed;
                for (int c = 0; c < 4; ++c) sum[c] += now[k] >> (c * 8) & 255u;
            }
        before = now;
        if (!changed) return;
        static const char *const looks[kLooks] = {"paint", "lamps", "mirror", "gleam", "around", "morph"};
        const int form = d.view ? static_cast<int>(d.view->form) : -1;
        std::fprintf(stderr, "[window] draw %3u to %u: %5u pixels now %3u %3u %3u alpha %3u; %4u triangles of %s%s, form %d turn %d first %u, key %08X texture %u (%ux%u), alpha %u..%u of the texture %u..%u, wanted %.1f..%.1f%s, depth %d%s\n", number, color, changed, sum[0] / changed, sum[1] / changed, sum[2] / changed, sum[3] / changed, d.indices / 3,
                     d.view ? "models, " : d.stream ? "strips" : "shapes", d.view ? looks[static_cast<int>(d.view->look)] : "", form, d.view ? d.view->turn : 0, d.first_vertex, d.pixel.bits, d.texture, images[d.texture].width, images[d.texture].height, d.alpha_least, d.alpha_most, d.texture_least, d.texture_most,
                     static_cast<double>(d.alpha_low) * 255, static_cast<double>(d.alpha_high) * 255, d.pixel.alpha_test ? "" : " (no test)", static_cast<int>(d.depth), d.depth_write ? " written" : "");
        if (d.palette && std::getenv("PS2_PROBE_PALETTE")) {
            const int n = images[d.texture].format == Format::Index8 ? 256 : 16;
            std::fprintf(stderr, "[window]    %d colours at %p:", n, static_cast<const void *>(d.palette));
            for (int k = 0; k < n; ++k) std::fprintf(stderr, " %08X", d.palette[k]);
            std::fprintf(stderr, "\n");
        }
        if (const char *const to = std::getenv("PS2_PROBE_SAVE")) {
            char name[256];
            std::snprintf(name, sizeof name, "%s%03u.ppm", to, number);
            if (std::FILE *f = std::fopen(name, "wb")) {
                std::fprintf(f, "P6\n%d %d\n255\n", w, h);
                for (const std::uint32_t c : now) std::fwrite(&c, 1, 3, f);
                std::fclose(f);
            }
        }
    }
    void probe(const Draw &d) {
        static const char *const spec = std::getenv("PS2_PROBE_PIXELS");
        static std::vector<std::pair<int, int>> places;
        static int when = -1;
        if (!spec) return;
        if (when < 0) {
            when = std::atoi(spec);
            for (const char *p = std::strchr(spec, ':'); p; p = std::strchr(p + 1, ':')) {
                int x = 0, y = 0;
                if (std::sscanf(p + 1, "%d,%d", &x, &y) == 2) places.push_back({x, y});
            }
        }
        if (pictures != when || images[color].width < 512) return;
        static std::map<std::pair<Handle, std::size_t>, std::uint32_t> was;
        static std::uint32_t number = 0;
        ++number;
        for (std::size_t k = 0; k < places.size(); ++k) {
            std::uint32_t now = 0;
            if (places[k].second >= static_cast<int>(images[color].height)) continue;
            glReadPixels(places[k].first, places[k].second, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &now);
            std::uint32_t &before = was[{color, k}];
            if (now == before) continue;
            const PixelKey key = d.pixel;
            static const char *const looks[kLooks] = {"paint", "lamps", "mirror", "gleam", "around", "morph"};
            std::fprintf(stderr, "[probe] %d,%d draw %u to %u: %08X -> %08X by %u triangles of %s%s, key %08X texture %u, alpha %u..%u of the texture %u..%u, wanted %.1f..%.1f, depth %d%s\n", places[k].first, places[k].second, number, color, before, now, d.indices / 3,
                         d.view ? "models, " : d.stream ? "strips" : "shapes", d.view ? looks[static_cast<int>(d.view->look)] : "", key.bits, d.texture, d.alpha_least, d.alpha_most, d.texture_least, d.texture_most, static_cast<double>(d.alpha_low) * 255, static_cast<double>(d.alpha_high) * 255, static_cast<int>(d.depth), d.depth_write ? " written" : "");
            if (d.view) {
                const auto &v = *d.view;
                std::fprintf(stderr, "[probe]    form %d turn %d first vertex %u; light", static_cast<int>(v.form), v.turn, d.first_vertex);
                for (int l = 0; l < (v.look == Look::Paint ? 3 : 16); ++l) std::fprintf(stderr, " (%.2f %.2f %.2f %.2f)", static_cast<double>(v.light[l][0]), static_cast<double>(v.light[l][1]), static_cast<double>(v.light[l][2]), static_cast<double>(v.light[l][3]));
                std::fprintf(stderr, "\n");
            }
            before = now;
        }
    }
    void print_counted() {
        if (counted.empty()) return;
        std::vector<std::pair<std::string, Counted>> all(counted.begin(), counted.end());
        std::sort(all.begin(), all.end(), [](const auto &a, const auto &b) { return a.second.seen > b.second.seen; });
        std::uint64_t seen = 0;
        for (const auto &[n, c] : all) seen += c.seen;
        std::fprintf(stderr, "[pixels] %.0f K gone over in this picture\n", seen / 1e3);
        for (const auto &[n, c] : all) std::fprintf(stderr, "[pixels] %7.1f K, kept %7.1f K, %4llu draws %6llu triangles: %s\n", c.seen / 1e3, c.kept / 1e3, static_cast<unsigned long long>(c.draws), static_cast<unsigned long long>(c.triangles), n.c_str());
        counted.clear();
    }
    void draw_one(const Draw &d) {
        const Quick quick = g_exactly ? Quick{} : quick_of(d);
        const Program &p = program(d.pixel, d.view, quick);
        glUseProgram(p.id);
        const Image &c = images[color];
        const float w = static_cast<float>(c.width), h = static_cast<float>(c.height);
        glUniform4f(p.scale, d.scale[0] * 2 / w, d.scale[1] * 2 / h, d.scale[2], 0);
        glUniform4f(p.offset, (d.offset[0] + 0.5f) * 2 / w - 1, (d.offset[1] + 0.5f) * 2 / h - 1, d.offset[2], 0);
        glUniform4f(p.map, d.texture_scale[0], d.texture_scale[1], d.texture_offset[0], d.texture_offset[1]);
        glUniform4fv(p.limits, 1, d.clamp);
        glUniform4f(p.test, quick.on ? quick.low : d.alpha_low, quick.on ? quick.high : d.alpha_high, d.fix, 0);
        if (d.pixel.shine()) glUniform4f(p.test, d.fog[0], d.fog[1], d.fog[2], 0);
        glUniform4fv(p.how, 1, quick.how);
        glUniform4fv(p.mistiness, 1, quick.fog);
        glUniform4f(p.fog, d.fog[0], d.fog[1], d.fog[2], 1);
        const float less = static_cast<float>(c.lines) / h;
        glUniform4f(p.window, d.scissor[0], d.scissor[1] * less, d.scissor[2], d.scissor[3] * less);
        if (d.pixel.shine()) glUniform4f(p.window, d.alpha_low, d.alpha_high, d.bits[0], d.bits[1]), glUniform4f(p.limits, d.clamp[0], d.clamp[1] / less, d.clamp[2], d.clamp[3]);
        glUniform4f(p.bits, d.bits[0], d.bits[1], 0, 0);
        glActiveTexture(GL_TEXTURE0);
        if (d.pixel.tone && d.pixel.special) {
            glUniform1i(glGetUniformLocation(p.id, "table"), 1);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, tone_texture);
            glActiveTexture(GL_TEXTURE0);
        }
        if (d.pixel.places()) glUniform4fv(glGetUniformLocation(p.id, "places"), static_cast<GLsizei>(d.pixel.places()), d.places[0]);
        if (d.pixel.shine()) {
            glUniform1i(glGetUniformLocation(p.id, "table"), 1);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, images[d.other].texture);
            for (const GLenum way : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, way, GL_CLAMP_TO_EDGE);
            for (const GLenum which : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, which, GL_LINEAR);
            glActiveTexture(GL_TEXTURE0);
        }
        if (d.pixel.tone && !d.pixel.special) glBindTexture(GL_TEXTURE_2D, tone_texture);
        else if (d.pixel.texture && !d.pixel.own) {
            glBindTexture(GL_TEXTURE_2D, shade(images[d.texture], d.palette));
            const Image &t = images[d.texture];
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, d.edge[0] || (t.width & (t.width - 1)) ? GL_CLAMP_TO_EDGE : GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, d.edge[1] || (t.height & (t.height - 1)) ? GL_CLAMP_TO_EDGE : GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, d.linear ? (d.view && images[d.texture].sizes > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR) : GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, d.linear ? GL_LINEAR : GL_NEAREST);
        }
        if (depth) {
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(d.depth == Depth::Always ? GL_ALWAYS : d.depth == Depth::GreaterEqual ? GL_GEQUAL : d.depth == Depth::Greater ? GL_GREATER : GL_NEVER);
            if (replay > 1) glDepthFunc(replay == 2 ? GL_GEQUAL : GL_ALWAYS);
            glDepthMask(d.depth_write && !counting && !(replay && d.pixel.blend));
        } else glDisable(GL_DEPTH_TEST);
        glColorMask(d.pixel.write_rgb && !counting, d.pixel.write_rgb && !counting, d.pixel.write_rgb && !counting, d.pixel.write_a && !counting);
        if (replay) glColorMask(0, 0, 0, 0);
        glDisable(GL_BLEND);
        const GpuVertex *const from = (d.stream ? strip_vertices : d.before ? v_before : v).data() + d.first_vertex;
        const std::uint16_t *const which = (d.stream || d.view ? strip_indices : d.before ? i_before : i).data() + d.first_index;
        std::uint32_t top = 0, bottom = 0xFFFF;
        for (std::uint32_t n = 0; n < d.indices; ++n) top = std::max<std::uint32_t>(top, which[n]), bottom = std::min<std::uint32_t>(bottom, which[n]);
        static const int quads = std::getenv("PS2_QUADS") ? std::atoi(std::getenv("PS2_QUADS")) : -1;
        if (pictures == quads && !d.view && (c.width <= 256 || (std::getenv("PS2_QUADS_ALL") && c.height <= 224)) && !counting) {
            std::fprintf(stderr, "[quad] to %u %ux%u key %08X from %u%s, %u indices:", color, c.width, c.height, d.pixel.bits, d.pixel.texture ? d.texture : 0, d.from_target ? " (target)" : "", d.indices);
            for (std::uint32_t n = 0; n < std::min(d.indices, 6u); ++n) {
                const GpuVertex &g = from[which[n]];
                const float q = g.q == 0 ? 1 : g.q, tw = d.pixel.texture && d.texture ? static_cast<float>(images[d.texture].width) : 1, th = d.pixel.texture && d.texture ? static_cast<float>(images[d.texture].height) : 1;
                std::fprintf(stderr, "  (%.1f %.1f | %.1f %.1f | %u %u)", static_cast<double>(g.x * d.scale[0] + d.offset[0]), static_cast<double>(g.y * d.scale[1] + d.offset[1]), static_cast<double>((g.s / q * d.texture_scale[0] + d.texture_offset[0]) * tw), static_cast<double>((g.t / q * d.texture_scale[1] + d.texture_offset[1]) * th), g.a, g.r);
            }
            std::fprintf(stderr, " window %u %u %u %u clamp %.1f %.1f %.1f %.1f\n", d.scissor[0], d.scissor[1], d.scissor[2], d.scissor[3], static_cast<double>(d.clamp[0]), static_cast<double>(d.clamp[1]), static_cast<double>(d.clamp[2]), static_cast<double>(d.clamp[3]));
        }
        std::vector<std::uint16_t> near(which, which + d.indices);
        for (std::uint16_t &n : near) n = static_cast<std::uint16_t>(n - bottom);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(d.indices * 2), near.data(), GL_STREAM_DRAW);
        if (d.view) {
            const View &e = *d.view;
            for (int n = 0; n < 4; ++n) glUniform4fv(p.view[n], 1, e.matrix[n]);
            glUniform4fv(p.view[4], 1, e.scale);
            glUniform4fv(p.view[5], 1, e.base);
            glUniform4f(p.view[6], e.one, e.texel, e.limit, 0);
            glUniform4f(p.view[7], e.power[0], e.power[1], e.power[2], 0);
            glUniform4fv(p.view[8], static_cast<GLsizei>(kLights[static_cast<int>(e.look)]), e.light[0]);
            const std::size_t each = kFormBytes[static_cast<int>(e.form)];
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>((top - bottom + 1) * each), model_memory.data() + (d.first_vertex + bottom) * each, GL_STREAM_DRAW);
            const auto part = [each](GLuint at, Place where, bool one) {
                static const GLenum kinds[4] = {GL_FLOAT, GL_SHORT, GL_BYTE, GL_UNSIGNED_BYTE};
                glVertexAttribPointer(at, where.count, kinds[where.kind], one, static_cast<GLsizei>(each), reinterpret_cast<void *>(static_cast<std::size_t>(where.offset)));
            };
            part(0, spot_of(e.form), false), part(1, paint_of(e.form), true), part(2, st_of(e.form), false);
            if (e.look == Look::Paint || e.look == Look::Morph) glDisableVertexAttribArray(3);
            else part(3, normal_of(e.form, e.look), false);
            for (GLuint at = 5; at < 8; ++at) (e.look == Look::Morph ? glEnableVertexAttribArray : glDisableVertexAttribArray)(at);
            if (e.look == Look::Morph) {
                Place second[3] = {spot_of(e.form), paint_of(e.form), st_of(e.form)};
                for (GLuint k = 0; k < 3; ++k) second[k].offset = static_cast<std::uint8_t>(second[k].offset + kFormBytes[3] / 2), part(5 + k, second[k], k == 1);
            }
            glDisableVertexAttribArray(4);
            if (e.turn && replay != 4) glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            glFrontFace((e.scale[0] * e.scale[1] > 0) == (e.turn == 1) ? GL_CCW : GL_CW);
            glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(d.indices), GL_UNSIGNED_SHORT, nullptr);
            glDisable(GL_CULL_FACE);
            glEnableVertexAttribArray(3);
            glEnableVertexAttribArray(4);
            for (GLuint at = 5; at < 8; ++at) glDisableVertexAttribArray(at);
            return;
        }
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>((top - bottom + 1) * sizeof(GpuVertex)), from + bottom, GL_STREAM_DRAW);
        glVertexAttribPointer(0, 2, GL_UNSIGNED_SHORT, GL_FALSE, 28, nullptr);
        glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, 28, reinterpret_cast<void *>(4));
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, 28, reinterpret_cast<void *>(8));
        glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, 28, reinterpret_cast<void *>(12));
        glVertexAttribPointer(4, 1, GL_UNSIGNED_BYTE, GL_TRUE, 28, reinterpret_cast<void *>(24));
        glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(d.indices), GL_UNSIGNED_SHORT, nullptr);
    }
    void write(Handle target, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h, const std::uint32_t *rgba) override {
        const Image &m = images[target];
        glBindTexture(GL_TEXTURE_2D, m.texture);
        h = std::min(h, m.height - y);
        if (m.lines == m.height) return glTexSubImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(x), static_cast<GLint>(y), static_cast<GLsizei>(w), static_cast<GLsizei>(h), GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        for (std::uint32_t line = y * m.lines / m.height; line < (y + h) * m.lines / m.height; ++line)
            glTexSubImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(x), static_cast<GLint>(line), static_cast<GLsizei>(w), 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba + std::clamp(line * m.height / m.lines, y, y + h - 1) * w - y * w);
    }
    void read(Handle target, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h, std::uint32_t *rgba, bool = true) override {
        bind_one(target, 0);
        const Image &m = images[target];
        if (m.lines != m.height) {
            std::vector<std::uint32_t> all(static_cast<std::size_t>(m.width) * m.lines);
            glReadPixels(0, 0, static_cast<GLsizei>(m.width), static_cast<GLsizei>(m.lines), GL_RGBA, GL_UNSIGNED_BYTE, all.data());
            for (std::uint32_t r = 0; r < h; ++r)
                for (std::uint32_t k = 0; k < w; ++k) rgba[r * w + k] = all[static_cast<std::size_t>(std::min((y + r) * m.lines / m.height, m.lines - 1)) * m.width + std::min(x + k, m.width - 1)];
            return;
        }
        glReadPixels(static_cast<GLint>(x), static_cast<GLint>(y), static_cast<GLsizei>(w), static_cast<GLsizei>(h), GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }
    void present(Handle target, float x, float y, float w, float h) override {
        const Image &m = images[target];
        const std::uint32_t more = std::max(1u, m.lines / m.height);
        shown->width = static_cast<std::uint32_t>(w);
        shown->height = static_cast<std::uint32_t>(h) * more;
        shown->rgba.resize(static_cast<std::size_t>(shown->width) * shown->height);
        if (more == 1) return read(target, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y), shown->width, shown->height, shown->rgba.data());
        bind_one(target, 0);
        std::fill(shown->rgba.begin(), shown->rgba.end(), 0u);
        glReadPixels(static_cast<GLint>(x), static_cast<GLint>(y * static_cast<float>(more)), static_cast<GLsizei>(w), static_cast<GLsizei>(std::min(shown->height, m.lines - static_cast<std::uint32_t>(y) * more)), GL_RGBA, GL_UNSIGNED_BYTE, shown->rgba.data());
    }
    std::uint32_t number = 0;
    std::vector<GpuVertex> strip_vertices = std::vector<GpuVertex>(131072);
    std::vector<std::uint16_t> strip_indices = std::vector<std::uint16_t>(524288);
    Stream stream() override {
        if (std::getenv("PS2_HIDDEN") || std::getenv("PS2_HIDDEN_SKIP")) {
            owner.resize(2 * strip_indices.size() + 2 * 65536);
            ps2::gs::strips::g_owner = owner.data();
        }
        return std::getenv("PS2_NO_STRIPS") ? Stream{} : Stream{strip_vertices.data(), strip_indices.data(), 131072, 524288};
    }
    std::vector<std::uint8_t> model_memory = std::vector<std::uint8_t>(std::getenv("PS2_MODELS_MB") ? static_cast<std::size_t>(std::atoi(std::getenv("PS2_MODELS_MB"))) << 20 : 24u << 20);
    Models models() override { return {model_memory.data(), static_cast<std::uint32_t>(model_memory.size()), (1u << kLooks) - 1, !std::getenv("PS2_NO_CUTS")}; }
    std::uint32_t next_frame() override {
        if (!scene.empty()) measure();
        v.swap(v_before), i.swap(i_before);
        if (v.empty()) v.resize(v_before.size()), i.resize(i_before.size());
        v_used = i_used = 0;
        print_counted();
        say_kinds();
        ++pictures;
        return ++number;
    }
    std::uint32_t finished() override { return number; }
};

}

void gl_exactly(bool on) { g_exactly = on; }
std::unique_ptr<Backend> make_gl_backend(Shown *shown) { return std::make_unique<Gl>(shown); }
