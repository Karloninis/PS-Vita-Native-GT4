#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
std::uint32_t word(std::uint32_t a) {
    std::uint32_t v = 0;
    if (a < ps2::kRamSize - 4) std::memcpy(&v, ps2::g_ram + a, 4);
    return v;
}
float number(std::uint32_t a) {
    const std::uint32_t v = word(a);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
struct Point { float x, z; };
float apart(Point a, Point b) { return std::hypot(a.x - b.x, a.z - b.z); }
}

void drive() {
    static const char *const how = std::getenv("PS2_DRIVE");
    if (!how) return;
    static const float most = std::atof(how) > 20 ? static_cast<float>(std::atof(how)) / 3.6f : 60.0f;
    static const bool tell = std::getenv("PS2_DRIVE_TELL");
    static const float grip = std::getenv("PS2_DRIVE_GRIP") ? static_cast<float>(std::atof(std::getenv("PS2_DRIVE_GRIP"))) : 6.5f;
    const std::uint32_t race = word(word(word(0x00617CF8) + 8)), first = race ? word(race + 0xA0) : 0;
    if (first < 0x100000 || first >= ps2::kRamSize) return;
    const std::uint32_t body = word(first + 0x18);
    if (body < 0x100000 || body >= ps2::kRamSize - 0x1000) return;
    const Point at{number(body + 0x888), number(body + 0x890)};
    const float turn = number(body + 0x674);
    static Point before{};
    static float speed = 0;
    speed += (std::min(apart(at, before) * 60.0f, 120.0f) - speed) * 0.2f;
    before = at;
    static std::uint32_t leads = 0;
    static std::vector<Point> line;
    std::uint32_t others[8];
    int many = 0;
    for (std::uint32_t car = word(first + 0xC); car >= 0x100000 && car < ps2::kRamSize && many < 8; car = word(car + 0xC)) others[many++] = car;
    for (std::uint32_t car = word(first + 0x10); car >= 0x100000 && car < ps2::kRamSize && many < 8; car = word(car + 0x10)) others[many++] = car;
    if (!many) return;
    static bool round = false;
    static const char *const from = std::getenv("PS2_DRIVE_LINE"), *const into = std::getenv("PS2_DRIVE_SAVE");
    if (from && line.empty()) {
        if (std::FILE *const f = std::fopen(from, "rb")) {
            for (Point q; std::fread(&q, sizeof q, 1, f) == 1;) line.push_back(q);
            std::fclose(f);
        }
        round = line.size() > 100, leads = 1;
    }
    if (!leads) {
        const float fx = -std::sin(turn), fz = -std::cos(turn);
        float best = 1e9f;
        for (int k = 0; k < many; ++k) {
            const std::uint32_t b = word(others[k] + 0x18);
            const Point p{number(b + 0x888), number(b + 0x890)};
            const float ahead = (p.x - at.x) * fx + (p.z - at.z) * fz, far = apart(p, at);
            if (ahead > 2 && far < best) best = far, leads = others[k];
        }
        if (!leads) leads = others[0];
        line.push_back(at);
    }
    const std::uint32_t b = round ? body : word(leads + 0x18);
    const Point p{number(b + 0x888), number(b + 0x890)};
    if (!round && (line.empty() || apart(p, line.back()) > 1.5f)) line.push_back(p);
    static bool saved = false;
    if (into && !saved && line.size() > 400)
        for (std::size_t k = 60; k < 120 && !saved; ++k)
            if (apart(line[k], line.back()) < 3.0f)
                if (std::FILE *const f = std::fopen(into, "wb")) {
                    std::fwrite(&line[k], sizeof(Point), line.size() - 1 - k, f), std::fclose(f), saved = true;
                    std::fprintf(stderr, "[drive] a lap of %zu points is in %s\n", line.size() - 1 - k, into);
                }
    static std::size_t near = 0;
    const std::size_t all = line.size();
    if (round && (apart(line[near], at) > 30.0f))
        for (std::size_t k = 0; k < all; ++k)
            if (apart(line[k], at) < apart(line[near], at)) near = k;
    for (std::size_t n = 0, k = near; n < 60 && (round || k < all); ++n, k = round ? (k + 1) % all : k + 1)
        if (apart(line[k], at) < apart(line[near], at)) near = k;
    const auto further = [&](float way) {
        std::size_t k = near;
        for (float gone = 0; gone < way && (round || k + 1 < all);) {
            const std::size_t next = round ? (k + 1) % all : k + 1;
            gone += apart(line[k], line[next]), k = next;
        }
        return k;
    };
    Point to = line[further(6.0f + speed * 0.45f)];
    if (round) {
        static float aside = 0;
        float wanted = 0;
        for (int k = 0; k < many; ++k) {
            const std::uint32_t o = word(others[k] + 0x18);
            const Point q{number(o + 0x888), number(o + 0x890)};
            const float fx = -std::sin(turn), fz = -std::cos(turn), ahead = (q.x - at.x) * fx + (q.z - at.z) * fz, right = (q.z - at.z) * fx - (q.x - at.x) * fz;
            if (ahead < -6 || ahead > 12 + speed * 0.9f || std::fabs(right) > 7) continue;
            const Point l = line[further(std::max(ahead, 0.0f))];
            const float line_right = (l.z - at.z) * fx - (l.x - at.x) * fz;
            wanted = right > line_right ? -4.2f : 4.2f;
        }
        aside += (wanted - aside) * 0.04f;
        const Point next = line[further(9.0f + speed * 0.45f)];
        const float dx = next.x - to.x, dz = next.z - to.z, size = std::max(std::hypot(dx, dz), 0.1f);
        to.x += -dz / size * aside, to.z += dx / size * aside;
    }
    const float fx = -std::sin(turn), fz = -std::cos(turn), dx = to.x - at.x, dz = to.z - at.z;
    const float side = std::atan2(dz * fx - dx * fz, dx * fx + dz * fz);
    float can = most;
    for (float way = 5; way < 30 + speed * 3.0f; way += 8) {
        const std::size_t a = further(way), m = further(way + 12), c = further(way + 24);
        if ((!round && c + 1 >= line.size()) || a == m || m == c) break;
        const float x1 = line[m].x - line[a].x, z1 = line[m].z - line[a].z, x2 = line[c].x - line[m].x, z2 = line[c].z - line[m].z;
        const float bend = std::fabs(std::atan2(x1 * z2 - z1 * x2, x1 * x2 + z1 * z2)), radius = 12.0f / std::max(bend, 0.01f);
        const float there = std::sqrt(grip * radius);
        can = std::min(can, std::sqrt(there * there + 2 * 0.7f * grip * way));
    }
    if (!round && near + 4 >= line.size()) can = std::min(can, 8.0f);
    static int stuck = 0;
    stuck = speed < 1.5f ? stuck + 1 : 0;
    const bool back = stuck % 400 > 250;
    std::uint16_t buttons = 0;
    if (back) buttons = 1u << 12;
    else if (speed < can - 0.5f) buttons = 1u << 14;
    else if (speed > can + 2.0f) buttons = 1u << 15;
    ps2::set_pad_buttons(buttons);
    ps2::set_pad_axis(2, static_cast<std::uint8_t>(std::clamp(128.0f + (back ? -side : side) * 2.2f * 127.0f, 0.0f, 255.0f)));
    static unsigned n = 0;
    if (tell && ++n % 600 == 0) std::fprintf(stderr, "[drive] frame %llu: %.0f km/h of %.0f, at %.0f %.0f, the line %.1f m away, point %zu of %zu\n", static_cast<unsigned long long>(ps2::frame_count()), static_cast<double>(speed * 3.6f), static_cast<double>(can * 3.6f), static_cast<double>(at.x), static_cast<double>(at.z), static_cast<double>(apart(line[near], at)), near, line.size());
}
