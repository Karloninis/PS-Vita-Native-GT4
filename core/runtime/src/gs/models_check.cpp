#include "models_check.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace ps2::models {

using namespace gs::fast;

namespace {

constexpr std::uint32_t kSize = 64;
constexpr float kDepth = 8388096.0f;

struct Corner {
    float spot[3];
    std::uint8_t paint[4] = {128, 128, 128, 128};
    float st[2] = {};
    float normal[3] = {0, 0, 1};
};

struct Test {
    Backend &gpu;
    Models room;
    Stream stream;
    Handle color = 0, depth = 0, image = 0;
    View view{};
    Draw draw;
    std::vector<std::uint32_t> pixels = std::vector<std::uint32_t>(kSize * kSize);
    std::string failed;

    explicit Test(Backend &b) : gpu(b), room(b.models()), stream(b.stream()) {
        const float a = 1001.0f / 999.0f, n = 2000.0f / 999.0f;
        const float matrix[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, -a, -1}, {0, 0, -n, 0}}, scale[4] = {32, -32, -kDepth, 0}, base[4] = {2048, 2048, kDepth, 255};
        std::memcpy(view.matrix, matrix, sizeof matrix);
        std::memcpy(view.scale, scale, sizeof scale);
        std::memcpy(view.base, base, sizeof base);
        view.limit = 1e30f;
        view.turn = 0;
        paint(1, 0);
        draw.pixel.write_rgb = draw.pixel.write_a = 1;
        draw.depth = Depth::Always;
        draw.view = &view;
        draw.scale[0] = draw.scale[1] = 1.0f / 16.0f, draw.scale[2] = 1.0f / 16777216.0f;
        draw.offset[0] = draw.offset[1] = 32.0f - 2048.0f;
        draw.texture_scale[0] = draw.texture_scale[1] = 1.0f;
        draw.scissor[2] = draw.scissor[3] = kSize;
    }
    void paint(float scale, float offset) {
        view.look = Look::Paint;
        for (int k = 0; k < 4; ++k) view.light[0][k] = scale, view.light[1][k] = offset, view.light[2][k] = 255;
    }
    void set(int k, float x, float y, float z, float w) { view.light[k][0] = x, view.light[k][1] = y, view.light[k][2] = z, view.light[k][3] = w; }

    void clear() {
        std::uint32_t v = 0, i = 0;
        GpuVertex *const to = gpu.vertices(4, v);
        std::uint16_t *const which = gpu.indices(6, i);
        if (!to || !which) return;
        for (std::uint32_t k = 0; k < 4; ++k) {
            to[k] = GpuVertex{};
            to[k].x = k & 1u ? kSize * 16 : 0, to[k].y = k & 2u ? kSize * 16 : 0, to[k].q = 1.0f;
        }
        static const std::uint16_t order[6] = {0, 1, 2, 2, 1, 3};
        std::memcpy(which, order, sizeof order);
        Draw d;
        d.pixel.write_rgb = d.pixel.write_a = 1;
        d.depth_write = true;
        d.scale[0] = d.scale[1] = 1.0f / 16.0f, d.scale[2] = 1.0f / 16777216.0f;
        d.first_vertex = v, d.first_index = i, d.indices = 6;
        d.scissor[2] = d.scissor[3] = kSize;
        gpu.draw(d);
    }

    void put(std::uint8_t *to, Form form, const Corner &c) const {
        const auto shorts = [](std::uint8_t *at, const float *from, int n, float scale) {
            for (int k = 0; k < n; ++k) {
                const std::int16_t v = static_cast<std::int16_t>(std::lrint(from[k] * scale));
                std::memcpy(at + k * 2, &v, 2);
            }
        };
        if (form == Form::Pair) return;
        std::memset(to, 0, kFormBytes[static_cast<int>(form)]);
        if (form == Form::Small) {
            shorts(to, c.spot, 3, 1);
            if (!reflects(view.look)) shorts(to + 8, c.st, 2, 4096);
            std::memcpy(to + 12, c.paint, 4);
            if (view.look != Look::Paint)
                for (int k = 0; k < 3; ++k) to[(reflects(view.look) ? 8 : 12) + k] = static_cast<std::uint8_t>(static_cast<std::int8_t>(std::lrint(c.normal[k] * 127)));
        } else {
            std::memcpy(to, c.spot, 12);
            std::memcpy(to + 12, c.paint, 4);
            std::memcpy(to + 16, c.st, 8);
            if (form == Form::Normal) shorts(to + 24, c.normal, 3, 32256);
        }
    }

    void show(Form form, const std::vector<Corner> &corners, const std::vector<std::uint16_t> &triangles, const std::vector<Corner> *second = nullptr) {
        constexpr std::uint32_t kFirst = 32768, kExtra = 100;
        const std::uint32_t each = kFormBytes[static_cast<int>(form)];
        for (std::size_t k = 0; k < corners.size(); ++k) {
            std::uint8_t *const to = room.memory + (kFirst + kExtra + k) * each;
            if (second) put(to, Form::Large, corners[k]), put(to + each / 2, Form::Large, (*second)[k]);
            else put(to, form, corners[k]);
        }
        const std::uint32_t at = used;
        used += static_cast<std::uint32_t>(triangles.size());
        for (std::size_t k = 0; k < triangles.size(); ++k) stream.indices[at + k] = static_cast<std::uint16_t>(triangles[k] + kExtra);
        view.form = form;
        view.one = form == Form::Small ? 1.0f / 127.0f : 1.0f / 32256.0f;
        view.texel = form == Form::Small ? 1.0f / 4096.0f : 1.0f;
        draw.first_vertex = kFirst;
        draw.first_index = at;
        draw.indices = static_cast<std::uint32_t>(triangles.size());
        gpu.draw(draw);
    }
    std::uint32_t used = 0;
    void fetch() {
        gpu.read(color, 0, 0, kSize, kSize, pixels.data());
        gpu.bind(color, depth);
    }

    bool is(std::uint32_t x, std::uint32_t y, const float *want, float most = 3.0f) const {
        std::uint8_t p[4];
        std::memcpy(p, &pixels[y * kSize + x], 4);
        for (int k = 0; k < 4; ++k)
            if (!(std::fabs(static_cast<float>(p[k]) - std::min(255.0f, std::max(0.0f, want[k]))) <= most)) return false;
        return true;
    }
    bool expect(bool good, const char *what) {
        if (good) return true;
        if (!failed.empty()) failed += ", ";
        failed += what;
        char text[40];
        std::snprintf(text, sizeof text, " (%08X)", static_cast<unsigned>(pixels[32 * kSize + 32]));
        failed += text;
        return false;
    }
};

std::vector<Corner> square(float half, float away) {
    std::vector<Corner> c(4);
    for (int k = 0; k < 4; ++k) {
        c[static_cast<std::size_t>(k)].spot[0] = k & 1 ? half : -half, c[static_cast<std::size_t>(k)].spot[1] = k & 2 ? -half : half, c[static_cast<std::size_t>(k)].spot[2] = -away;
        c[static_cast<std::size_t>(k)].st[0] = k & 1 ? 1.0f : 0.0f, c[static_cast<std::size_t>(k)].st[1] = k & 2 ? 1.0f : 0.0f;
    }
    return c;
}

const float kNothing[4] = {0, 0, 0, 0};

}

Checked check(Backend &gpu) {
    Checked result;
    Test t(gpu);
    if (!t.room.memory || t.room.bytes < (32768 + 200) * 48 || !t.stream.indices) {
        result.failed = "no room";
        return result;
    }
    t.color = gpu.target(kSize, kSize, false, kSize);
    t.depth = gpu.target(kSize, kSize, true, kSize);
    const std::uint32_t four[4] = {0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFF00FFFFu};
    std::vector<std::uint32_t> texels(16 * 16);
    for (std::uint32_t y = 0; y < 16; ++y)
        for (std::uint32_t x = 0; x < 16; ++x) texels[y * 16 + x] = four[(y / 8) * 2 + x / 8];
    t.image = gpu.texture(Format::Rgba8, 16, 16, texels.data(), 64);
    if (!t.color || !t.depth || !t.image) {
        result.failed = "no memory";
        return result;
    }
    gpu.bind(t.color, t.depth);
    const std::vector<std::uint16_t> both = {0, 1, 2, 2, 1, 3};
    const auto texel = [&](int n) {
        static float f[4];
        for (int k = 0; k < 4; ++k) f[k] = static_cast<float>(four[n] >> (k * 8) & 0xFFu);
        return f;
    };
    static const char *const forms[4] = {"small", "large", "normals", "pairs"};
    char name[40];
    bool looks[kLooks] = {true, true, true, true, true, true};
    const auto judge = [&](Look look, Form form, bool good) {
        static const char *const names[kLooks] = {"paint", "lamps", "mirror", "gleam", "around", "morph"};
        std::snprintf(name, sizeof name, "%s %s", forms[static_cast<int>(form)], names[static_cast<int>(look)]);
        looks[static_cast<int>(look)] &= t.expect(good, name);
    };

    for (const Form form : {Form::Small, Form::Large}) {
        std::vector<Corner> c = square(50, 100);
        for (Corner &k : c) k.paint[0] = 200, k.paint[1] = 100, k.paint[2] = 50, k.paint[3] = 128;
        t.clear();
        t.paint(0.5f, 20);
        t.show(form, c, both);
        t.fetch();
        const float want[4] = {120, 70, 45, 84};
        judge(Look::Paint, form, t.is(17, 17, want) && t.is(46, 46, want) && t.is(32, 32, want) && t.is(13, 32, kNothing) && t.is(51, 32, kNothing) && t.is(32, 13, kNothing) && t.is(32, 51, kNothing));
        t.clear();
        t.paint(1, 0);
        t.draw.pixel.texture = 1, t.draw.pixel.function = 1, t.draw.pixel.texture_alpha = 1, t.draw.texture = t.image;
        t.show(form, c, both);
        t.draw.pixel.texture = 0, t.draw.pixel.function = 0, t.draw.pixel.texture_alpha = 0, t.draw.texture = 0;
        t.fetch();
        const bool good = t.is(22, 22, texel(0)) && t.is(42, 22, texel(1)) && t.is(22, 42, texel(2)) && t.is(42, 42, texel(3));
        std::snprintf(name, sizeof name, "%s texture", forms[static_cast<int>(form)]);
        looks[0] &= t.expect(good, name);
    }
    {
        std::vector<Corner> c = square(20, 100), d = square(60, 100);
        for (Corner &k : c) k.paint[0] = 200, k.paint[1] = 100, k.paint[2] = 40, k.paint[3] = 128;
        for (Corner &k : d) k.paint[0] = 120, k.paint[1] = 60, k.paint[2] = 80, k.paint[3] = 128;
        t.clear();
        t.paint(0.5f, 20);
        t.view.look = Look::Morph;
        t.set(3, 0.25f, 0.75f, 0, 0);
        t.show(Form::Pair, c, both, &d);
        t.fetch();
        const float want[4] = {90, 55, 55, 84};
        judge(Look::Morph, Form::Pair, t.is(17, 17, want) && t.is(46, 46, want) && t.is(32, 32, want) && t.is(13, 32, kNothing) && t.is(51, 32, kNothing) && t.is(32, 13, kNothing) && t.is(32, 51, kNothing));
        for (Corner &k : c) k.st[0] = k.st[0] * 2 - 0.5f;
        for (Corner &k : d) k.st[0] = (k.st[0] - 0.25f * (k.st[0] * 2 - 0.5f)) / 0.75f;
        t.clear();
        t.paint(1, 0);
        t.view.look = Look::Morph;
        t.draw.pixel.texture = 1, t.draw.pixel.function = 1, t.draw.pixel.texture_alpha = 1, t.draw.texture = t.image;
        t.show(Form::Pair, c, both, &d);
        t.draw.pixel.texture = 0, t.draw.pixel.function = 0, t.draw.pixel.texture_alpha = 0, t.draw.texture = 0;
        t.fetch();
        judge(Look::Morph, Form::Pair, t.is(22, 22, texel(0)) && t.is(42, 22, texel(1)) && t.is(22, 42, texel(2)) && t.is(42, 42, texel(3)));
        t.view.look = Look::Paint;
    }

    for (const Form form : {Form::Small, Form::Normal}) {
        const float n[3] = {61 / 127.0f, -76 / 127.0f, 81 / 127.0f};
        std::vector<Corner> c = square(8, 100);
        for (Corner &k : c) {
            std::memcpy(k.normal, n, sizeof n);
            k.paint[0] = 120, k.paint[1] = 80, k.paint[2] = 60, k.paint[3] = 128;
        }
        {
            t.view.look = Look::Lamps;
            t.set(0, 1, 0, 0, -1), t.set(1, 0, -1, 0, 0), t.set(2, 0, 0, 1, 0);
            t.set(3, 10, 20, 30, 128);
            t.set(4, 100, 0, 0, 0), t.set(5, 0, 100, 0, 0), t.set(6, 0, 0, 100, 0), t.set(7, 200, 200, 200, 200);
            t.set(8, n[0], 0, 1, 0), t.set(9, n[1], 0, 0, 0), t.set(10, n[2], 1, 0, -1);
            t.set(11, 60, 0, 0, 0), t.set(12, 0, 400, 0, 0), t.set(13, 0, 0, 90000, 0), t.set(14, 0, 0, 0, 100);
            t.set(15, 255, 255, 110, 128);
            bool good = true;
            for (int p = 0; p < 3; ++p) {
                for (int k = 0; k < 3; ++k) t.view.power[k] = k == p ? 1.0f : 0.0f;
                const float by = p == 0 ? 4.0f : p == 1 ? 8.0f : 16.0f;
                const float want[4] = {10 + 100 * n[0] + 60 * std::pow(n[0] * n[0] + n[1] * n[1] + n[2] * n[2], by), 20 - 100 * n[1] + 400 * std::pow(n[2], by), std::min(110.0f, 30 + 100 * n[2] + 90000 * std::pow(n[0], by)), 128};
                t.clear();
                t.show(form, c, both);
                t.fetch();
                good &= t.is(32, 32, want, 4) && t.is(20, 32, kNothing);
            }
            judge(Look::Lamps, form, good);
        }
        const float eye[3] = {0, 0, 4000};
        const float v[3] = {0 - eye[0], 0 - eye[1], -100 - eye[2]}, d = v[0] * n[0] + v[1] * n[1] + v[2] * n[2], far = 1.0f / std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        float r[3];
        for (int k = 0; k < 3; ++k) r[k] = v[k] - 2 * d * n[k];
        {
            t.view.look = Look::Mirror;
            t.set(0, 0.6f, 0.8f, 0, 0), t.set(1, -0.8f, 0.6f, 0, 0), t.set(2, 0, 0, 1, 0), t.set(3, eye[0], eye[1], eye[2], 1);
            t.set(4, 1.2f, 1.0f, 0.8f, 1), t.set(5, 0.5f, 0.7f, 0.2f, 0);
            float g[3];
            for (int k = 0; k < 3; ++k) g[k] = (t.view.light[0][k] * r[0] + t.view.light[1][k] * r[1] + t.view.light[2][k] * r[2]) * far;
            const float h = 0.5f / std::sqrt(g[0] * g[0] + g[1] * g[1] + (g[2] + 1) * (g[2] + 1)), s = g[0] * h + 0.5f, u = 0.5f - g[1] * h;
            const float want[4] = {120 * (1.2f + 0.5f * d * far), 80 * (1.0f + 0.7f * d * far), 60 * (0.8f + 0.2f * d * far), 128};
            t.clear();
            t.show(form, c, both);
            t.fetch();
            bool good = t.is(32, 32, want, 4) && t.is(20, 32, kNothing);
            t.clear();
            t.draw.pixel.texture = 1, t.draw.pixel.function = 1, t.draw.pixel.texture_alpha = 1, t.draw.texture = t.image;
            t.show(form, c, both);
            t.draw.pixel.texture = 0, t.draw.pixel.function = 0, t.draw.pixel.texture_alpha = 0, t.draw.texture = 0;
            t.fetch();
            good &= t.is(32, 32, texel((u > 0.5f ? 2 : 0) + (s > 0.5f ? 1 : 0)));
            judge(Look::Mirror, form, good);
        }
        {
            t.view.look = Look::Around;
            t.set(4, 1.2f, 1.0f, 0.8f, 1), t.set(5, 0.5f, 0.7f, 0.2f, 0);
            const float want[4] = {120 * (1.2f + 0.5f * d * far), 80 * (1.0f + 0.7f * d * far), 60 * (0.8f + 0.2f * d * far), 128};
            bool good = true;
            for (int q = 0; q < 4; ++q) {
                const float a = 0.3f + 1.5707963f * static_cast<float>(q), x = std::cos(a), y = std::sin(a);
                t.set(0, x, 0, -y, 0.09f), t.set(1, 0, 1, 0, 0.13f), t.set(2, y, 0, x, -0.15f), t.set(3, eye[0], eye[1], eye[2], 0.4f);
                float g[3];
                for (int k = 0; k < 3; ++k) g[k] = t.view.light[0][k] * r[0] + t.view.light[1][k] * r[1] + t.view.light[2][k] * r[2];
                const float turn = g[0] - g[2] >= 0 ? (g[0] + g[2] >= 0 ? g[2] / g[0] : 6 - g[0] / g[2]) : (g[0] + g[2] >= 0 ? 2 - g[0] / g[2] : 4 + g[2] / g[0]);
                const float high = g[1] * far, s = turn * 0.09f + 0.13f, u = (high * high * high + 2 * high) * -0.15f + 0.4f;
                t.clear();
                t.show(form, c, both);
                t.fetch();
                good &= t.is(32, 32, want, 4) && t.is(20, 32, kNothing);
                t.clear();
                t.draw.pixel.texture = 1, t.draw.pixel.function = 1, t.draw.pixel.texture_alpha = 1, t.draw.texture = t.image;
                t.show(form, c, both);
                t.draw.pixel.texture = 0, t.draw.pixel.function = 0, t.draw.pixel.texture_alpha = 0, t.draw.texture = 0;
                t.fetch();
                good &= t.is(32, 32, texel((u > 0.5f ? 2 : 0) + (s > 0.5f ? 1 : 0)));
                if (std::getenv("PS2_MODELS_CHECK_TELL")) std::fprintf(stderr, "around, quarter %d: %.3f %.3f, pixel %08X\n", q, static_cast<double>(s), static_cast<double>(u), static_cast<unsigned>(t.pixels[32 * kSize + 32]));
            }
            judge(Look::Around, form, good);
        }
        {
            t.view.look = Look::Gleam;
            const float sharp = 0.9f / ((r[0] * 0.0f + r[1] * -1.0f + r[2] * 0.2f) * far);
            t.set(0, 0, 0, 0, 0), t.set(1, -1 * sharp, 0, 0, 0), t.set(2, 0.2f * sharp, 0, 0, 0), t.set(3, eye[0], eye[1], eye[2], 1), t.set(4, 250, 200, 100, 0);
            bool good = true;
            for (int p = 1; p < 3; ++p) {
                for (int k = 0; k < 3; ++k) t.view.power[k] = k == p ? 1.0f : 0.0f;
                const float by = std::pow(0.9f, p == 1 ? 8.0f : 16.0f), want[4] = {250 * by, 200 * by, 100 * by, 128};
                t.clear();
                t.show(form, c, both);
                t.fetch();
                good &= t.is(32, 32, want, 6) && t.is(20, 32, kNothing);
            }
            judge(Look::Gleam, form, good);
        }
    }

    const float grey[4] = {128, 128, 128, 128};
    t.paint(1, 0);
    {
        const std::vector<std::uint16_t> one = {0, 1, 2}, other = {0, 2, 1};
        bool good = true;
        for (int turn = 0; turn < 3; ++turn)
            for (int way = 0; way < 2; ++way) {
                t.view.turn = static_cast<std::uint8_t>(turn);
                t.clear();
                t.show(Form::Small, square(50, 100), way ? other : one);
                t.fetch();
                good &= t.is(22, 22, !turn || (turn == 1) == (way == 1) ? grey : kNothing);
            }
        t.view.turn = 0;
        result.sides = t.expect(good, "sides");
    }
    {
        t.draw.depth = Depth::GreaterEqual;
        t.draw.depth_write = true;
        t.clear();
        bool good = true;
        const float away[5] = {20, 40, 20, 19.9f, 500}, shown[5] = {50, 50, 100, 120, 120}, mine[5] = {50, 70, 100, 120, 140};
        for (int k = 0; k < 5; ++k) {
            std::vector<Corner> c = square(away[k] * 0.5f, away[k]);
            for (Corner &p : c) p.paint[0] = p.paint[1] = p.paint[2] = static_cast<std::uint8_t>(mine[k]);
            t.show(Form::Large, c, both);
            t.fetch();
            const float want[4] = {shown[k], shown[k], shown[k], 128};
            good &= t.is(32, 32, want) && t.is(18, 18, want);
        }
        t.draw.depth = Depth::Always;
        t.draw.depth_write = false;
        result.depth = t.expect(good, "depth");
    }
    for (unsigned k = 0; k < kLooks && looks[0] && result.sides && result.depth; ++k) result.looks |= looks[k] ? 1u << k : 0u;
    {
        bool good = true;
        t.clear();
        std::vector<Corner> c(4);
        for (int k = 0; k < 4; ++k) c[static_cast<std::size_t>(k)].spot[0] = k & 1 ? 300.0f : -300.0f, c[static_cast<std::size_t>(k)].spot[1] = -2, c[static_cast<std::size_t>(k)].spot[2] = k & 2 ? 20.0f : -900.0f;
        t.show(Form::Small, c, both);
        t.fetch();
        for (const std::uint32_t x : {3u, 32u, 60u}) good &= t.is(x, 61, grey) && t.is(x, 45, grey) && t.is(x, 36, grey) && t.is(x, 29, kNothing) && t.is(x, 12, kNothing) && t.is(x, 2, kNothing);
        result.cuts = t.expect(good, "behind the eye");
        t.clear();
        c = square(30000, 10);
        t.show(Form::Small, c, both);
        t.fetch();
        good = t.is(1, 1, grey) && t.is(62, 1, grey) && t.is(32, 32, grey) && t.is(1, 62, grey) && t.is(62, 62, grey);
        result.cuts &= t.expect(good, "far out");
        t.clear();
        c = square(50, -100);
        t.show(Form::Small, c, both);
        t.fetch();
        result.cuts &= t.expect(t.is(32, 32, kNothing) && t.is(20, 40, kNothing), "all behind");
    }
    {
        std::vector<Corner> c(6);
        const float at[6][3] = {{-3.1f, 1.7f, -4.3f}, {2.9f, 2.3f, -7.7f}, {-2.3f, -2.1f, -3.1f}, {4.7f, -3.3f, -9.1f}, {9.1f, 5.3f, -23.7f}, {7.7f, -6.1f, -17.3f}};
        for (std::size_t k = 0; k < 6; ++k) std::memcpy(c[k].spot, at[k], 12);
        const std::vector<std::uint16_t> strip = {0, 1, 2, 2, 1, 3, 1, 4, 3, 3, 4, 5};
        t.draw.depth = Depth::GreaterEqual;
        t.draw.depth_write = true;
        t.clear();
        t.paint(1, 0);
        t.show(Form::Large, c, strip);
        t.fetch();
        std::vector<std::uint32_t> under = t.pixels;
        t.draw.depth_write = false;
        for (int k = 0; k < 16; ++k) t.set(k, 0, 0, 0, 0);
        t.set(3, 255, 0, 255, 128), t.set(15, 255, 255, 255, 255);
        t.view.look = Look::Lamps;
        t.show(Form::Normal, c, strip);
        t.fetch();
        std::uint32_t covered = 0, missing = 0;
        for (std::size_t k = 0; k < under.size(); ++k)
            if (under[k] & 0xFFFFFFu) ++covered, missing += t.pixels[k] == under[k];
        char text[60];
        std::snprintf(text, sizeof text, "same place (%u of %u)", static_cast<unsigned>(missing), static_cast<unsigned>(covered));
        t.expect(covered > 600 && !missing, text);
        t.draw.depth = Depth::Always;
    }
    result.failed = t.failed;
    gpu.bind(0, 0);
    gpu.free_texture(t.image, false);
    gpu.free_target(t.color);
    gpu.free_target(t.depth);
    return result;
}

Pixels check_pixels(Backend &gpu, const std::function<void(bool)> &exactly) {
    constexpr std::uint32_t kEach = 16, kRow = kSize / kEach, kCount = kRow * kRow;
    Pixels result;
    const Handle to = gpu.target(kSize, kSize, false, kSize);
    std::uint8_t pattern[256];
    std::uint32_t colors[256];
    static const std::uint8_t clear[8] = {0, 1, 32, 64, 100, 127, 128, 255};
    for (std::uint32_t n = 0; n < 256; ++n) {
        const std::uint32_t r = n & 8u ? n * 73 & 255u : n & 16u ? 255 : 0, g = n & 32u ? n * 151 & 255u : 255 - r, b = n * 91 & 255u;
        pattern[n] = static_cast<std::uint8_t>(n), colors[n] = r | g << 8 | b << 16 | static_cast<std::uint32_t>(clear[n & 7u]) << 24;
    }
    static const std::uint8_t paints[kCount][5] = {{128, 128, 128, 128, 255}, {255, 255, 255, 128, 255}, {0, 0, 0, 128, 200}, {128, 128, 128, 0, 100}, {128, 128, 128, 64, 0}, {255, 0, 128, 255, 128}, {64, 64, 64, 32, 255}, {200, 100, 50, 100, 30},
                                                    {0, 0, 0, 0, 255}, {16, 240, 130, 127, 254}, {128, 128, 128, 255, 60}, {90, 90, 90, 128, 255}, {1, 2, 3, 1, 255}, {255, 255, 255, 255, 255}, {127, 126, 125, 124, 180}, {100, 150, 200, 80, 1}};
    Draw d;
    d.texture = gpu.texture(Format::Index8, 16, 16, pattern, 16, false);
    std::uint32_t *const table = gpu.palette(256, colors);
    d.palette = table;
    if (!to || !d.texture || !table) return {1, 1, "; no room"};
    d.scale[0] = d.scale[1] = 1.0f / 16.0f;
    d.texture_scale[0] = d.texture_scale[1] = 1;
    d.scissor[2] = d.scissor[3] = kSize;
    d.alpha_low = 45.0f / 255;
    d.fix = 0.6f;
    d.fog[0] = 0.2f, d.fog[1] = 0.5f, d.fog[2] = 0.9f;
    PixelKey solid;
    solid.write_rgb = solid.write_a = solid.texture = solid.texture_alpha = solid.straight = 1;
    PixelKey flat = solid, rgb = solid, foggy = solid, tested = solid, divided = solid, usual = solid, more = solid, fixed = solid, less = solid, with_fog = solid, without = solid, left = solid;
    flat.texture = flat.texture_alpha = flat.straight = 0, flat.fog = 1;
    rgb.texture_alpha = 0;
    foggy.fog = 1;
    tested.alpha_test = 1;
    divided.straight = 0;
    for (PixelKey *const k : {&usual, &more, &fixed, &less, &with_fog, &without, &left}) k->blend = k->unit = k->d = 1;
    usual.b = with_fog.b = without.b = left.b = fixed.b = 1;
    more.b = 2;
    fixed.c = 2;
    less.a = 2, less.b = 0;
    with_fog.fog = 1;
    without.texture_alpha = 0;
    left.alpha_test = 1;
    const struct {
        const char *name;
        PixelKey key;
        float high;
    } kinds[] = {{"plain", solid, 1}, {"flat", flat, 1}, {"rgb", rgb, 1}, {"fog", foggy, 1}, {"tested", tested, 1}, {"between", tested, 111.5f / 255}, {"divided", divided, 1},
                 {"blended", usual, 1}, {"added", more, 1}, {"fixed", fixed, 1}, {"less", less, 1}, {"blended, fog", with_fog, 1}, {"blended, rgb", without, 1}, {"blended, tested", left, 1}};
    static const std::uint16_t corners[6] = {0, 1, 2, 2, 1, 3};
    std::vector<std::uint32_t> before(kSize * kSize), pictures[2] = {before, before};
    for (std::uint32_t y = 0; y < kSize; ++y)
        for (std::uint32_t x = 0; x < kSize; ++x) before[y * kSize + x] = 0x80000000u | x * 4 | y * 4 << 8 | (x * y * 5 & 255u) << 16;
    for (const auto &kind : kinds) {
        ++result.kinds;
        d.pixel = kind.key, d.alpha_high = kind.high;
        for (const bool exact : {false, true}) {
            exactly(exact);
            gpu.bind(0, 0, 0);
            gpu.write(to, 0, 0, kSize, kSize, before.data());
            gpu.bind(to, 0, 0);
            for (std::uint32_t n = 0; n < kCount; ++n) {
                std::uint32_t first = 0, which = 0;
                GpuVertex *const v = gpu.vertices(4, first);
                std::uint16_t *const i = gpu.indices(6, which);
                if (!v || !i) return {1, 1, "; no room"};
                for (std::uint32_t k = 0; k < 4; ++k) {
                    GpuVertex one{};
                    one.x = static_cast<std::uint16_t>((n % kRow + (k & 1u)) * kEach * 16), one.y = static_cast<std::uint16_t>((n / kRow + (k >> 1)) * kEach * 16);
                    one.r = paints[n][0], one.g = paints[n][1], one.b = paints[n][2], one.a = paints[n][3], one.fog = paints[n][4];
                    one.q = kind.key.straight ? 1.0f : 2.0f;
                    one.s = k & 1u ? one.q : 0, one.t = k & 2u ? one.q : 0;
                    v[k] = one;
                }
                std::memcpy(i, corners, sizeof corners);
                d.first_vertex = first, d.first_index = which, d.indices = 6;
                gpu.draw(d);
            }
            gpu.read(to, 0, 0, kSize, kSize, pictures[exact].data());
        }
        exactly(false);
        const auto part = [](std::uint32_t v, unsigned c) { return static_cast<int>(v >> c * 8 & 255u); };
        unsigned others = 0;
        std::uint32_t where = 0;
        int most = 0;
        for (std::uint32_t n = 0; n < kSize * kSize; ++n) {
            const std::uint32_t color = colors[n / kSize % kEach * 16 + n % kEach];
            const std::uint8_t *const paint = paints[n / kSize / kEach * kRow + n % kSize / kEach];
            bool bright = false;
            for (unsigned c = 0; c < 3; ++c) bright |= kind.key.texture && part(color, c) * paint[c] > 255 * 128;
            const int alpha = kind.key.texture_alpha ? part(color, 3) * paint[3] / 128 : paint[3];
            if ((kind.key.fog && bright) || (kind.key.blend && !kind.key.c && alpha > 128)) continue;
            for (unsigned c = 0; c < (kind.key.blend ? 3u : 4u); ++c)
                if (const int e = std::abs(part(pictures[0][n], c) - part(pictures[1][n], c)); e > 4) {
                    ++others;
                    if (e > most) most = e, where = n;
                }
        }
        if (!others) continue;
        ++result.wrong;
        const std::uint32_t x = where % kSize, y = where / kSize;
        const std::uint8_t *const paint = paints[y / kEach * kRow + x / kEach];
        char text[220];
        std::snprintf(text, sizeof text, "; %s: %u, at %u,%u %08X instead of %08X (texture %08X, colour %02X%02X%02X%02X, fog %02X, before %08X)", kind.name, others, static_cast<unsigned>(x), static_cast<unsigned>(y), static_cast<unsigned>(pictures[0][where]), static_cast<unsigned>(pictures[1][where]),
                      static_cast<unsigned>(colors[y % kEach * 16 + x % kEach]), paint[3], paint[2], paint[1], paint[0], paint[4], static_cast<unsigned>(before[where]));
        result.text += text;
    }
    gpu.bind(0, 0, 0);
    gpu.free_texture(d.texture, false), gpu.free_palette(table, 256);
    gpu.free_target(to);
    return result;
}

}
