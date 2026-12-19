#include "between.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2::gs::between {

using fast::GpuVertex;
using fast::View;

namespace {

constexpr float kAround = 3.6f;

constexpr std::uint32_t kKept = 16;
struct Kept {
    std::atomic<std::uint64_t> frame{~0ull};
    Moment m;
} g_kept[kKept];
std::atomic<std::uint64_t> g_newest{~0ull};
std::atomic<std::uint64_t> g_decided[kKept];
Counts g_counts;

bool take(std::uint64_t frame, Moment &to) {
    const Kept &k = g_kept[frame % kKept];
    if (k.frame.load(std::memory_order_acquire) != frame) return false;
    to = k.m;
    std::atomic_thread_fence(std::memory_order_acquire);
    return k.frame.load(std::memory_order_relaxed) == frame;
}

float dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

using Rows = float[3][4];

void of(const float (&columns)[4][4], Rows &to) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) to[r][c] = columns[c][r];
}
void times(const Rows &a, const Rows &b, Rows &to) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) to[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] + (c == 3 ? a[r][3] : 0);
}
void back(const Rows &a, Rows &to) {
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) to[r][c] = a[c][r];
        to[r][3] = -(a[0][r] * a[0][3] + a[1][r] * a[1][3] + a[2][r] * a[2][3]);
    }
}
void of(const Moment::Place &car, Rows &to) {
    const float sx = std::sin(car.turn[0]), cx = std::cos(car.turn[0]), sy = std::sin(car.turn[1]), cy = std::cos(car.turn[1]), sz = std::sin(car.turn[2]), cz = std::cos(car.turn[2]);
    const float m[3][3] = {{cy * cz + sy * sx * sz, -cy * sz + sy * sx * cz, sy * cx}, {cx * sz, cx * cz, -sx}, {-sy * cz + cy * sx * sz, sy * sz + cy * sx * cz, cy * cx}};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) to[r][c] = m[r][c];
        to[r][3] = car.at[r];
    }
}
const Moment::Car *same(const Moment &m, std::uint32_t which) {
    for (std::uint32_t n = 0; n < m.cars; ++n)
        if (m.car[n].which == which) return &m.car[n];
    return nullptr;
}

}

Counts take_counts() {
    const Counts c = g_counts;
    g_counts = {};
    return c;
}
void not_possible(bool spoilt) { ++(spoilt ? g_counts.spoilt : g_counts.elsewhere); }

void moment(const Moment &m) {
    Kept &k = g_kept[m.frame % kKept];
    k.frame.store(~0ull, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    k.m = m;
    k.frame.store(m.frame, std::memory_order_release);
    g_newest.store(m.frame, std::memory_order_release);
}

void decided(std::uint64_t frame, bool picture) { g_decided[frame % kKept].store(frame * 2 + picture, std::memory_order_release); }
bool has_own(std::uint64_t frame) { return g_decided[frame % kKept].load(std::memory_order_acquire) == frame * 2 + 1; }
bool left_out(std::uint64_t frame) { return frame && g_decided[frame % kKept].load(std::memory_order_acquire) == frame * 2; }

bool shows_world(const View &v) { return v.scale[0] > 256.0f && v.scale[0] < 321.0f && std::fabs(v.base[0] - 2048.0f) < 1.0f && std::fabs(v.base[1] - 2048.0f) < 1.0f; }

bool Motion::prepare(const View *const *views, std::size_t count, std::uint32_t number, unsigned later) {
    constexpr int kMost = 48;
    struct Seen { const View *view; float row[4], size; } seen[kMost];
    int many = 0;
    for (std::size_t n = 0; n < count && many < kMost; ++n) {
        const View &v = *views[n];
        if (!shows_world(v)) continue;
        const float w[3] = {v.matrix[0][3], v.matrix[1][3], v.matrix[2][3]}, size = std::sqrt(dot(w, w));
        if (!(size > 1e-9f)) continue;
        bool known = false;
        for (int k = 0; k < many && !known; ++k) known = seen[k].row[3] == -v.matrix[3][3] && std::fabs(seen[k].row[0] * size + w[0]) < 1e-6f * size && std::fabs(seen[k].row[1] * size + w[1]) < 1e-6f * size;
        if (known) continue;
        seen[many++] = {&v, {-w[0] / size, -w[1] / size, -w[2] / size, -v.matrix[3][3]}, size};
    }
    const std::uint64_t newest = g_newest.load(std::memory_order_acquire);
    if (!many || newest == ~0ull) return ++g_counts.no_eye, false;
    int best = 0;
    float best_off = 1e9f;
    const View *fits = nullptr;
    Moment m;
    const std::uint64_t this_one = newest - static_cast<std::uint32_t>(static_cast<std::uint32_t>(newest) - number);
    for (std::uint64_t f = number ? this_one : newest; f + 13 > newest && f != ~0ull; --f) {
        if (!take(f, m)) break;
        int found = 0;
        float off = 0;
        const View *first = nullptr;
        for (int k = 0; k < many; ++k) {
            const float *const r = seen[k].row;
            const float turned = std::max({std::fabs(r[0] - m.eye[0][2]), std::fabs(r[1] - m.eye[1][2]), std::fabs(r[2] - m.eye[2][2])}), away = std::fabs(r[3] - m.eye[3][2]);
            if (turned > 2e-4f || away > 0.02f) continue;
            ++found, off += turned * 100 + away;
            if (!first) first = seen[k].view;
        }
        if (!found) {
            if (number) break;
            continue;
        }
        off /= static_cast<float>(found);
        if (found > best || (found == best && off < best_off)) best = found, best_off = off, fits = first, now_ = m;
        if (number) break;
    }
    if (!fits) return ++g_counts.no_eye, false;
    if (!take(now_.frame + later, then_)) return ++g_counts.no_next, false;

    Rows eye, eye_then, from, way;
    of(now_.eye, eye), of(then_.eye, eye_then);
    back(eye, from);
    times(eye_then, from, way);
    const float gone = std::sqrt(way[0][3] * way[0][3] + way[1][3] * way[1][3] + way[2][3] * way[2][3]);
    if (gone > 3.0f * static_cast<float>(later) || way[0][0] < 0.98f || way[1][1] < 0.98f || way[2][2] < 0.98f || !(now_.narrow > 0) || !(then_.narrow > 0)) return ++g_counts.jumped, false;

    const float (&f)[4][4] = fits->matrix;
    const float x[3] = {f[0][0], f[1][0], f[2][0]}, y[3] = {f[0][1], f[1][1], f[2][1]}, z[3] = {f[0][2], f[1][2], f[2][2]}, w[3] = {f[0][3], f[1][3], f[2][3]}, ww = dot(w, w), size = std::sqrt(ww);
    wide_ = std::sqrt(dot(x, x)) / size, high_ = std::sqrt(dot(y, y)) / size;
    const float more = then_.narrow / now_.narrow;
    wide_then_ = wide_ * more, high_then_ = high_ * more;
    far_ = -dot(z, w) / ww, near_ = f[3][2] + far_ * f[3][3];
    std::memcpy(scale_, fits->scale, 16), std::memcpy(base_, fits->base, 16);
    if (!(wide_ > 0.1f) || !(high_ > 0.1f)) return ++g_counts.no_eye, false;

    std::memcpy(world_.m, way, sizeof way);
    count_ = 0;
    for (std::uint32_t k = 0; k < now_.cars; ++k) {
        const Moment::Car &a = now_.car[k], *const b = same(then_, a.which);
        if (!b) continue;
        const float by[3] = {b->here.at[0] - a.here.at[0], b->here.at[1] - a.here.at[1], b->here.at[2] - a.here.at[2]};
        if (dot(by, by) > 9.0f * static_cast<float>(later * later)) continue;
        Rows car, car_then, undo, gone_on, seen_from;
        of(a.here, car), of(b->here, car_then);
        back(car, undo);
        times(car_then, undo, gone_on);
        times(eye_then, gone_on, seen_from);
        times(seen_from, from, way);
        std::memcpy(cars_[count_].m, way, sizeof way);
        for (int r = 0; r < 3; ++r) at_[count_][r] = eye[r][0] * a.here.at[0] + eye[r][1] * a.here.at[1] + eye[r][2] * a.here.at[2] + eye[r][3];
        ++count_;
    }
    struct { float nearest = 1e9f; unsigned parts = 0; } about[kCars];
    for (std::size_t n = 0; n < count; ++n) {
        const View &v = *views[n];
        if (!shows_world(v)) continue;
        const float px = v.matrix[3][0] / wide_, py = v.matrix[3][1] / high_, pz = -v.matrix[3][3];
        for (std::uint32_t k = 0; k < count_; ++k) {
            const float d[3] = {px - at_[k][0], py - at_[k][1], pz - at_[k][2]}, far = dot(d, d);
            if (far > 4.0f) continue;
            ++about[k].parts;
            if (far < about[k].nearest) about[k].nearest = far;
        }
    }
    bool lost = false;
    for (std::uint32_t k = 0; k < count_; ++k) {
        if (about[k].parts < 12) continue;
        ++g_counts.cars;
        if (about[k].nearest < 0.25f * 0.25f) continue;
        ++g_counts.lost, lost = true;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (static const bool tell = std::getenv("PS2_BETWEEN_TELL"); tell) std::fprintf(stderr, "[between] %llu: car %u is at %.3f %.3f %.3f before the eye, but the nearest part of it %.3f away from there, of %u\n", static_cast<unsigned long long>(now_.frame), k, static_cast<double>(at_[k][0]), static_cast<double>(at_[k][1]), static_cast<double>(at_[k][2]), static_cast<double>(std::sqrt(about[k].nearest)), about[k].parts);
#endif
    }
    if (lost) return false;
    ++g_counts.pictures;
    return true;
}

void Motion::apply(const Way &way, View &v, bool far) const {
    float ww = 0, zw = 0;
    for (int c = 0; c < 3; ++c) ww += v.matrix[c][3] * v.matrix[c][3], zw += v.matrix[c][2] * v.matrix[c][3];
    if (!(ww > 0)) return;
    const float deep = -zw / ww, near = v.matrix[3][2] + deep * v.matrix[3][3];
    const float a = 1.0f / wide_, b = 1.0f / high_;
    const float (&m)[3][4] = way.m;
    const float rx[3] = {wide_then_ * m[0][0] * a, wide_then_ * m[0][1] * b, -wide_then_ * m[0][2]}, ry[3] = {high_then_ * m[1][0] * a, high_then_ * m[1][1] * b, -high_then_ * m[1][2]}, rw[3] = {-m[2][0] * a, -m[2][1] * b, m[2][2]};
    for (int c = 0; c < 4; ++c) {
        const float x = v.matrix[c][0], y = v.matrix[c][1], w = v.matrix[c][3], one = c == 3 && !far ? 1.0f : 0.0f;
        const float to = rw[0] * x + rw[1] * y + rw[2] * w - one * m[2][3];
        v.matrix[c][0] = rx[0] * x + rx[1] * y + rx[2] * w + one * wide_then_ * m[0][3];
        v.matrix[c][1] = ry[0] * x + ry[1] * y + ry[2] * w + one * high_then_ * m[1][3];
        v.matrix[c][2] = (c == 3 ? near : 0.0f) - deep * to;
        v.matrix[c][3] = to;
    }
}

void Motion::move(View &v) {
    if (!shows_world(v)) return;
    ++g_counts.views;
    const float x = v.matrix[3][0] / wide_, y = v.matrix[3][1] / high_, z = -v.matrix[3][3];
    if (std::fabs(x) < 1e-3f && std::fabs(y) < 1e-3f && std::fabs(z) < 1e-3f) return apply(world_, v, true);
    int which = -1;
    float least = kAround * kAround;
    for (std::uint32_t k = 0; k < count_; ++k) {
        const float d[3] = {x - at_[k][0], y - at_[k][1], z - at_[k][2]}, far = dot(d, d);
        if (far < least) least = far, which = static_cast<int>(k);
    }
    if (which >= 0 && least > 1.0f) {
        const float up[3] = {v.matrix[1][0] / wide_, v.matrix[1][1] / high_, -v.matrix[1][3]}, size = std::sqrt(dot(up, up));
        const float *const u = now_.eye[1];
        if (size > 0 && std::fabs(up[0] - u[0] * size) < 2e-5f * size && std::fabs(up[1] - u[1] * size) < 2e-5f * size && std::fabs(up[2] - u[2] * size) < 2e-5f * size) which = -1;
    }
    if (which >= 0) ++g_counts.moving;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const bool tell = std::getenv("PS2_MOMENT_VIEWS"); tell && which == 0) {
        const float d[3] = {x - at_[0][0], y - at_[0][1], z - at_[0][2]};
        float size = 0, zx = 0, zy = 0, zz = 0;
        for (int c = 0; c < 3; ++c) size += v.matrix[2][c == 2 ? 3 : c] * v.matrix[2][c == 2 ? 3 : c] / (c == 0 ? wide_ * wide_ : c == 1 ? high_ * high_ : 1);
        size = std::sqrt(size), zx = v.matrix[2][0] / wide_ / size, zy = v.matrix[2][1] / high_ / size, zz = -v.matrix[2][3] / size;
        float own[3][4], world[3][4];
        for (int c = 0; c < 4; ++c) own[0][c] = v.matrix[c][0] / wide_, own[1][c] = v.matrix[c][1] / high_, own[2][c] = -v.matrix[c][3];
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) world[r][c] = now_.eye[r][0] * (own[0][c] - (c == 3 ? now_.eye[3][0] : 0)) + now_.eye[r][1] * (own[1][c] - (c == 3 ? now_.eye[3][1] : 0)) + now_.eye[r][2] * (own[2][c] - (c == 3 ? now_.eye[3][2] : 0));
        std::fprintf(stderr, "[world] %llu", static_cast<unsigned long long>(now_.frame));
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) std::fprintf(stderr, " %.9g", static_cast<double>(world[r][c]));
        std::fprintf(stderr, "\n");
        std::fprintf(stderr, "[part] %llu look %d: %.4f %.4f %.4f before the eye, %.4f %.4f %.4f from the car's place %.4f %.4f %.4f; its z goes %.5f %.5f %.5f\n", static_cast<unsigned long long>(now_.frame), static_cast<int>(v.look), static_cast<double>(x), static_cast<double>(y), static_cast<double>(z), static_cast<double>(d[0]), static_cast<double>(d[1]), static_cast<double>(d[2]),
                     static_cast<double>(at_[0][0]), static_cast<double>(at_[0][1]), static_cast<double>(at_[0][2]), static_cast<double>(zx), static_cast<double>(zy), static_cast<double>(zz));
    }
#endif
    apply(which >= 0 ? cars_[which] : world_, v, false);
}

bool Motion::move(const fast::Draw &d, const GpuVertex *from, GpuVertex *to, std::uint32_t count) {
    if (d.view || !d.stream || d.depth == fast::Depth::Always || d.depth == fast::Depth::Never || !count) return false;
    const float (&m)[3][4] = world_.m;
    const float top = near_ * scale_[2], down = base_[2] - far_ * scale_[2], a = 1.0f / (16.0f * scale_[0] * wide_), b = 1.0f / (16.0f * scale_[1] * high_), bx = base_[0] * 16.0f, by = base_[1] * 16.0f;
    for (std::uint32_t k = 0; k < count; ++k) {
        GpuVertex g = from[k];
        const float w = top / (g.z - down);
        if (!(w > 0.05f) || !(w < 1e5f)) return false;
        const float x = (static_cast<float>(g.x) - bx) * a * w, y = (static_cast<float>(g.y) - by) * b * w, z = -w;
        const float to_x = m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3], to_y = m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3], to_w = -(m[2][0] * x + m[2][1] * y + m[2][2] * z + m[2][3]);
        if (!(to_w > 0.02f)) return false;
        const float less = 1.0f / to_w, change = w * less;
        g.x = static_cast<std::uint16_t>(std::clamp(to_x * wide_then_ * scale_[0] * 16.0f * less + bx + 0.5f, 0.0f, 65535.0f));
        g.y = static_cast<std::uint16_t>(std::clamp(to_y * high_then_ * scale_[1] * 16.0f * less + by + 0.5f, 0.0f, 65535.0f));
        g.z = std::max(top * less + down, 0.0f);
        g.s *= change, g.t *= change, g.q *= change;
        to[k] = g;
    }
    g_counts.strips += count;
    return true;
}

}
