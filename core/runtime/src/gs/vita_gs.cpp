#ifdef PS2_VITA

#include "vita_gs.hpp"

#include <arm_neon.h>
#include <cstring>

namespace ps2::gs::vita {

namespace {

Frame *g_frame = nullptr;
NextFrame g_next = nullptr;
float g_width = 960.0f, g_height = 544.0f;

struct Setup {
    std::uint32_t generation = ~0u, context = 2;
    float32x4_t scale, offset;
    float window[2][4] = {};
    bool depth_always = false;
} g_setup;

constexpr float kPs2Width = 640.0f, kPs2Height = 448.0f;
constexpr float kDepth = 0.9998f;

const Setup &setup(const State &s) {
    const std::uint32_t attr = static_cast<std::uint32_t>((s.prmodecont & 1u) ? s.prim : s.prmode);
    const std::uint32_t ctx = (attr >> 9) & 1u;
    if (g_setup.generation == g_setup_generation && g_setup.context == ctx) return g_setup;
    const Context &c = s.ctx[ctx];
    const float ox = static_cast<float>(static_cast<std::uint32_t>(c.xyoffset) & 0xFFFFu) / 16.0f, oy = static_cast<float>(static_cast<std::uint32_t>(c.xyoffset >> 32) & 0xFFFFu) / 16.0f;
    const std::uint32_t zpsm = static_cast<std::uint32_t>(c.zbuf >> 24) & 0xFu;
    const float zmax = zpsm == 0 ? 4294967296.0f : zpsm == 1 ? 16777216.0f : 65536.0f;
    const float sx = g_width / kPs2Width, sy = g_height / kPs2Height;
    g_setup.scale = float32x4_t{sx / 16.0f, sy / 16.0f, -1.0f / zmax, 0.0f};
    g_setup.offset = float32x4_t{-ox * sx, -oy * sy, 1.0f, 0.0f};
    const float window[2][4] = {{2.0f / kPs2Width, -2.0f / kPs2Height, -kDepth * 2.0f / zmax, 0.0f}, {-ox * 2.0f / kPs2Width - 1.0f, oy * 2.0f / kPs2Height + 1.0f, kDepth, 0.0f}};
    std::memcpy(g_setup.window, window, sizeof window);
    g_setup.depth_always = !((c.test >> 16) & 1u) || ((c.test >> 17) & 3u) == 1u;
    g_setup.generation = g_setup_generation;
    g_setup.context = ctx;
    const std::uint32_t buffer = static_cast<std::uint32_t>(c.frame) & 0x1FFu;
    if (g_next && (!g_frame || g_frame->buffer != buffer)) {
        g_frame = g_next(g_frame);
        if (g_frame) g_frame->buffer = buffer;
    }
    return g_setup;
}

Batch *room(const Setup &u, std::uint32_t points, std::uint32_t indices) {
    Frame *f = g_frame;
    if (!f) return nullptr;
    if (f->point_count + points > f->point_room || f->index_count + indices > f->index_room) {
        f->overflow = true;
        return nullptr;
    }
    Batch *b = f->batches.empty() ? nullptr : &f->batches.back();
    if (!b || b->shape || b->depth_always != u.depth_always || f->point_count - b->first_point + points > 65535u) {
        f->batches.push_back(Batch{f->point_count, f->index_count, 0, u.depth_always});
        b = &f->batches.back();
    }
    return b;
}

void put(Point *to, const Setup &u, std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint32_t color) {
    const float32x4_t v = vmlaq_f32(u.offset, vcvtq_f32_u32(uint32x4_t{x, y, z, 0}), u.scale);
    vst1q_u32(reinterpret_cast<std::uint32_t *>(to), vsetq_lane_u32(color, vreinterpretq_u32_f32(v), 3));
}

}

void start(NextFrame next, float width, float height) {
    g_next = next;
    g_frame = nullptr;
    g_setup.generation = ~0u;
    g_width = width;
    g_height = height;
}

bool started() { return g_next; }

void draw(const State &s, const Vertex *q, int count) {
    const std::uint32_t prim = static_cast<std::uint32_t>(s.prim) & 7u;
    const Setup &u = setup(s);
    const auto color = [](const Vertex &v) { return v.r | static_cast<std::uint32_t>(v.g) << 8 | static_cast<std::uint32_t>(v.b) << 16 | 0xFF000000u; };
    if (prim == 6 && count == 2) {
        Batch *b = room(u, 4, 6);
        if (!b) return;
        Frame &f = *g_frame;
        Point *p = f.points + f.point_count;
        const std::uint32_t c = color(q[1]);
        put(p + 0, u, q[0].x, q[0].y, q[1].z, c);
        put(p + 1, u, q[1].x, q[0].y, q[1].z, c);
        put(p + 2, u, q[0].x, q[1].y, q[1].z, c);
        put(p + 3, u, q[1].x, q[1].y, q[1].z, c);
        const auto base = static_cast<std::uint16_t>(f.point_count - b->first_point);
        static const std::uint16_t order[6] = {0, 1, 2, 2, 1, 3};
        for (int i = 0; i < 6; ++i) f.indices[f.index_count + static_cast<std::uint32_t>(i)] = static_cast<std::uint16_t>(base + order[i]);
        f.point_count += 4;
        f.index_count += 6;
        b->indices += 6;
        return;
    }
    if (count != 3) return;
    Batch *b = room(u, 3, 3);
    if (!b) return;
    Frame &f = *g_frame;
    const bool smooth = (((s.prmodecont & 1u) ? s.prim : s.prmode) >> 3) & 1u;
    const auto base = static_cast<std::uint16_t>(f.point_count - b->first_point);
    for (int i = 0; i < 3; ++i) {
        put(f.points + f.point_count + i, u, q[i].x, q[i].y, q[i].z, color(smooth ? q[i] : q[2]));
        f.indices[f.index_count + static_cast<std::uint32_t>(i)] = static_cast<std::uint16_t>(base + i);
    }
    f.point_count += 3;
    f.index_count += 3;
    b->indices += 3;
}

void add_run(const gpu_vu::Run &run, const float *constants) {
    State &s = g_state;
    if (run.changed) {
        std::uint64_t tag;
        std::memcpy(&tag, constants + run.shape->prim_at * 4, 8);
        s.prim = (tag >> 47) & 0x7FFu;
        s.count = 0;
    }
    const Setup &u = setup(s);
    Frame *f = g_frame;
    if (!f) return;
    static std::vector<float> latest;
    const std::uint32_t floats = run.shape->constants * 4;
    if (run.changed) latest.assign(constants, constants + floats);
    if (run.changed || f->constants.empty()) f->constants.insert(f->constants.end(), latest.begin(), latest.end());
    Batch b{0, run.first_index, run.indices, u.depth_always};
    b.shape = run.shape;
    b.chunk = run.chunk;
    b.constants = static_cast<std::uint32_t>(f->constants.size()) - floats;
    std::memcpy(b.window, u.window, sizeof b.window);
    f->batches.push_back(b);
}

std::uint32_t packet(const std::uint8_t *data, std::uint32_t qwc) {
    std::uint64_t tag, regs;
    std::memcpy(&tag, data, 8);
    std::memcpy(&regs, data + 8, 8);
    const std::uint32_t nloop = static_cast<std::uint32_t>(tag) & 0x7FFFu, nreg = static_cast<std::uint32_t>(tag >> 60);
    const bool pre = (tag >> 46) & 1u, packed = ((tag >> 58) & 3u) == 0;
    const std::uint32_t prim = static_cast<std::uint32_t>(tag >> 47) & 0x7FFu;
    if (!packed || !pre || (prim & 7u) != 4u || nloop < 3) return 0;
    std::uint32_t lead;
    if (nreg == 3 && (regs & 0xFFFu) == 0x412u) lead = 1;
    else if (nreg == 2 && (regs & 0xFFu) == 0x41u) lead = 0;
    else return 0;
    const std::uint32_t length = 1 + nloop * nreg;
    if (length > qwc) return 0;

    State &s = g_state;
    s.prim = prim;
    s.count = 0;
    const Setup &u = setup(s);
    Batch *b = room(u, nloop, (nloop - 2) * 3);
    if (!b) return length;
    Frame &f = *g_frame;
    const std::uint8_t *at = data + 16 + lead * 16;
    const std::uint32_t stride = nreg * 16;
    Point *to = f.points + f.point_count;
    std::uint16_t *index = f.indices + f.index_count;
    std::uint32_t n = f.point_count - b->first_point;
    const uint32x4_t bits = {0xFFFFu, 0xFFFFu, 0x0FFFFFF0u, 0u};
    const float32x4_t sixteenth = {1.0f, 1.0f, 1.0f / 16.0f, 0.0f};
    const float32x4_t scale = vmulq_f32(u.scale, sixteenth), offset = u.offset;
    for (std::uint32_t i = 0; i < nloop; ++i, ++n, ++to, at += stride) {
        const uint32x4_t rgba = vld1q_u32(reinterpret_cast<const std::uint32_t *>(at));
        const uint32x4_t xyz = vld1q_u32(reinterpret_cast<const std::uint32_t *>(at + 16));
        const float32x4_t v = vmlaq_f32(offset, vcvtq_f32_u32(vandq_u32(xyz, bits)), scale);
        const uint8x8_t c = vmovn_u16(vcombine_u16(vmovn_u32(rgba), vdup_n_u16(0)));
        const uint32x2_t opaque = vorr_u32(vreinterpret_u32_u8(c), vdup_n_u32(0xFF000000u));
        const uint32x2_t zc = vext_u32(vdup_lane_u32(vget_high_u32(vreinterpretq_u32_f32(v)), 0), opaque, 1);
        vst1q_u32(reinterpret_cast<std::uint32_t *>(to), vcombine_u32(vget_low_u32(vreinterpretq_u32_f32(v)), zc));
        std::uint32_t w;
        std::memcpy(&w, at + 28, 4);
        if (i >= 2 && !(w & 0x8000u)) {
            index[0] = static_cast<std::uint16_t>(n - 2);
            index[1] = static_cast<std::uint16_t>(n - 1);
            index[2] = static_cast<std::uint16_t>(n);
            index += 3;
        }
    }
    const std::uint32_t made = static_cast<std::uint32_t>(index - (f.indices + f.index_count));
    f.point_count += nloop;
    f.index_count += made;
    b->indices += made;
    return length;
}

}

#endif
