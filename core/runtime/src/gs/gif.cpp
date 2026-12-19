#include "gif.hpp"

#include "gs.hpp"
#include "queue.hpp"
#include "../beside.hpp"
#include "../ipu/film.hpp"
#ifdef PS2_VITA
#include "vita_gs.hpp"
#endif
#ifdef PS2_HW
#include "fast.hpp"
#include "strips.hpp"
#include "../spans.hpp"
#endif

#include "ps2/memory.hpp"
#include "ps2/state.hpp"

#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <vector>

namespace ps2::gif {

namespace {

struct Path {
    bool active = false;
    std::uint32_t nloop = 0, loop = 0, nreg = 0, reg = 0, flg = 0;
    std::uint64_t regs = 0;
    bool eop = false;
    bool address_data = false;
};

Path g_paths[4];
std::uint32_t g_stat = 0;
std::uint64_t g_tags[4][4];

template <typename Sink>
void walk(Path &p, const std::uint8_t *data, std::uint32_t qwc, Sink &sink) {
    for (std::uint32_t i = 0; i < qwc; ++i) {
        Reg128 q;
        std::memcpy(&q, data + static_cast<std::size_t>(i) * 16, 16);
        if (!p.active) {
            p.nloop = static_cast<std::uint32_t>(q.d[0]) & 0x7FFFu;
            p.eop = (q.d[0] >> 15) & 1u;
            p.flg = static_cast<std::uint32_t>(q.d[0] >> 58) & 3u;
            p.nreg = static_cast<std::uint32_t>(q.d[0] >> 60) & 0xFu;
            if (!p.nreg) p.nreg = 16;
            p.regs = q.d[1];
            p.loop = 0;
            p.reg = 0;
            sink.tag(p, q);
            p.active = p.nloop != 0;
            continue;
        }
        switch (p.flg) {
        case 0:
            sink.packed(static_cast<std::uint32_t>(p.regs >> (p.reg * 4)) & 0xFu, q);
            if (++p.reg >= p.nreg) {
                p.reg = 0;
                if (++p.loop >= p.nloop) p.active = false;
            }
            break;
        case 1:
            for (int half = 0; half < 2 && p.active; ++half) {
                sink.reglist(static_cast<std::uint32_t>(p.regs >> (p.reg * 4)) & 0xFu, q.d[half]);
                if (++p.reg >= p.nreg) {
                    p.reg = 0;
                    if (++p.loop >= p.nloop) p.active = false;
                }
            }
            break;
        default: {
            const std::uint32_t run = std::min(qwc - i, p.nloop - p.loop);
            sink.image(data + static_cast<std::size_t>(i) * 16, run);
            p.loop += run;
            i += run - 1;
            if (p.loop >= p.nloop) p.active = false;
            break;
        }
        }
    }
}

struct GsSink {
    int path;
    void tag(const Path &p, const Reg128 &q) {
        ++g_tags[path][p.flg];
        gs::g_state.q = 1.0f;
        if (((q.d[0] >> 46) & 1u) && p.flg == 0) gs::write(0x00, (q.d[0] >> 47) & 0x7FFu);
    }
    void packed(std::uint32_t reg, const Reg128 &q) { gs::write_packed(reg, q); }
    void reglist(std::uint32_t reg, std::uint64_t value) { gs::write(reg, value); }
    void image(const std::uint8_t *data, std::uint32_t qwords) { gs::write_image(data, qwords); }
};

void scan(Path &p, const std::uint8_t *data, std::uint32_t qwc) {
    std::uint32_t i = 0;
    while (i < qwc) {
        Reg128 q;
        if (!p.active) {
            std::memcpy(&q, data + static_cast<std::size_t>(i) * 16, 16);
            p.nloop = static_cast<std::uint32_t>(q.d[0]) & 0x7FFFu;
            p.flg = static_cast<std::uint32_t>(q.d[0] >> 58) & 3u;
            p.nreg = static_cast<std::uint32_t>(q.d[0] >> 60) & 0xFu;
            if (!p.nreg) p.nreg = 16;
            p.regs = q.d[1];
            p.loop = 0;
            p.reg = 0;
            p.address_data = false;
            if (p.flg == 0)
                for (std::uint32_t r = 0; r < p.nreg; ++r) p.address_data = p.address_data || ((p.regs >> (r * 4)) & 0xFu) == 0xEu;
            p.active = p.nloop != 0;
            ++i;
            continue;
        }
        if (p.flg == 0 && p.address_data) {
            for (; i < qwc && p.active; ++i) {
                const std::uint8_t *at = data + static_cast<std::size_t>(i) * 16;
                if (((p.regs >> (p.reg * 4)) & 0xFu) == 0xEu && at[8] >= 0x50 && at[8] <= 0x62) {
                    std::uint64_t value;
                    std::memcpy(&value, at, 8);
                    if (at[8] >= 0x60) gs::signal(at[8], value);
                    else if (at[8] <= 0x53) gs::note_transfer(at[8], value);
                }
                if (++p.reg >= p.nreg) {
                    p.reg = 0;
                    if (++p.loop >= p.nloop) p.active = false;
                }
            }
            continue;
        }
        const std::uint64_t done = static_cast<std::uint64_t>(p.loop) * p.nreg + p.reg;
        const std::uint64_t left = static_cast<std::uint64_t>(p.nloop) * p.nreg - done;
        std::uint64_t take, used;
        if (p.flg == 0) {
            take = used = std::min<std::uint64_t>(left, qwc - i);
        } else if (p.flg == 1) {
            take = std::min<std::uint64_t>((left + 1) / 2, qwc - i);
            used = std::min<std::uint64_t>(take * 2, left);
        } else {
            take = std::min<std::uint64_t>(p.nloop - p.loop, qwc - i);
            p.loop += static_cast<std::uint32_t>(take);
            if (p.loop >= p.nloop) p.active = false;
            i += static_cast<std::uint32_t>(take);
            continue;
        }
        p.loop = static_cast<std::uint32_t>((done + used) / p.nreg);
        p.reg = static_cast<std::uint32_t>((done + used) % p.nreg);
        if (used == left) p.active = false;
        i += static_cast<std::uint32_t>(take);
    }
}

Path g_scan[4];
Path g_list_scan;
Path g_own_scan[4];
const std::uint8_t *g_own_from = nullptr;
std::uint32_t g_own_bytes = 0;

#ifdef PS2_CHECK_REFS
std::uint64_t print_of(const std::uint8_t *p, std::size_t n) {
    std::uint64_t h = n;
    for (std::size_t i = 0; i + 8 <= n; i += 8) {
        std::uint64_t v;
        std::memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    return h;
}
std::atomic<std::uint32_t> g_late_images{0};
#endif

void follow(Path &p, const std::uint8_t *data, std::uint32_t qwc) {
    for (std::uint32_t i = 0; i < qwc;) {
        if (!p.active) {
            std::uint64_t tag;
            std::memcpy(&tag, data + static_cast<std::size_t>(i++) * 16, 8);
            const std::uint32_t nloop = static_cast<std::uint32_t>(tag) & 0x7FFFu;
            std::uint32_t nreg = static_cast<std::uint32_t>(tag >> 60) & 0xFu;
            if (!nreg) nreg = 16;
            p.flg = static_cast<std::uint32_t>(tag >> 58) & 3u;
            p.nloop = p.flg == 0 ? nloop * nreg : p.flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
            p.loop = 0;
            p.active = p.nloop != 0;
            continue;
        }
        const std::uint32_t take = std::min(p.nloop - p.loop, qwc - i);
        p.loop += take;
        i += take;
        if (p.loop >= p.nloop) p.active = false;
    }
}

struct Piece {
    std::vector<std::uint8_t> own;
    const std::uint8_t *data = nullptr;
    std::uint32_t qwc = 0, done = 0;
    bool image = false;
};
struct Held {
    bool masked = false, mid_packet = false, flowing = false;
    std::uint64_t left = 0;
    bool eop = false;
    std::deque<Piece> pieces;
} g_held;
bool g_by_name = false;

bool sent_before(const std::uint8_t *data, std::uint32_t qwc) {
    struct Sent {
        std::uint32_t at = ~0u, qwc = 0;
        std::uint64_t print = 0;
        std::uint32_t known = 0;
    };
    constexpr std::uint32_t kWays = 4;
    struct Set {
        Sent of[kWays];
    };
    static Set by_thread[2][1024];
    const bool vector = gs::queue::role() == gs::queue::Role::Vu;
    Set *const sets = by_thread[vector];
    const std::uint32_t at = static_cast<std::uint32_t>(data - g_ram), words = qwc * 2, step = std::max(1u, words / 6);
    Set &s = sets[((at >> 4) * 2654435761u) >> 22];
    const std::uint32_t known = vector ? beside::g_sending : 0;
    if (known)
        for (const Sent &o : s.of)
            if (o.at == at && o.qwc == qwc && o.known && beside::untouched(at, qwc * 16, o.known)) return true;
    std::uint64_t h = qwc;
    for (std::uint32_t i = step / 2; i < words; i += step) {
        std::uint64_t v;
        std::memcpy(&v, data + static_cast<std::size_t>(i) * 8, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    std::uint32_t k = 0;
    while (k < kWays - 1 && s.of[k].at != at) ++k;
    const bool same = s.of[k].at == at && s.of[k].qwc == qwc && s.of[k].print == h;
    for (; k; --k) s.of[k] = s.of[k - 1];
    s.of[0] = {at, qwc, h, known};
    return same;
}

bool hold_here() { return !gs::queue::vu_active() || gs::queue::role() == gs::queue::Role::Vu; }

void out(int path, const std::uint8_t *data, std::uint32_t qwc, bool image) {
    if (!qwc) return;
    const bool in_ram = data >= g_ram && data + static_cast<std::size_t>(qwc) * 16 <= g_ram + kRamSize;
    if (ipu::film::g_any && in_ram) ipu::film::fill_in(data, qwc * 16);
    const auto all_image = [&](const Path &p) { return p.active && p.flg >= 2 && p.nloop - p.loop >= qwc; };
    if (!gs::queue::active()) {
        render(path, data, qwc);
        return;
    }
    if (gs::queue::role() != gs::queue::Role::Vu) {
        const bool whole = all_image(g_scan[path]);
        image = whole && qwc >= 8 && in_ram;
        scan(g_scan[path], data, qwc);
        if (image && path == 3 && !sent_before(data, qwc)) image = false;
    } else if (!image && path == 2) {
        Path &p = g_list_scan;
        const bool whole = all_image(p);
        image = whole && qwc >= 8 && in_ram;
        follow(p, data, qwc);
        if (image && (static_cast<std::size_t>(data - g_own_from) < g_own_bytes || !sent_before(data, qwc))) image = false;
    }
#ifdef PS2_HW
    if (path == 1 && !image && gs::strips::on() && hold_here()) {
        gs::strips::send(data, qwc);
        return;
    }
#endif
    if (image) {
#ifdef PS2_CHECK_REFS
        const std::uint64_t at[2] = {reinterpret_cast<std::uintptr_t>(data), print_of(data, qwc * 16ull)};
#else
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(data);
#endif
        gs::queue::post(gs::queue::kGifRef, static_cast<std::uint32_t>(path), qwc, &at, sizeof at);
    } else gs::queue::post(gs::queue::kGif, static_cast<std::uint32_t>(path), qwc, data, qwc * 16);
}

std::uint32_t packet_length(const std::uint8_t *data, std::uint32_t qwc) {
    Held &h = g_held;
    std::uint32_t i = 0;
    while (i < qwc) {
        if (!h.left) {
            std::uint64_t tag;
            std::memcpy(&tag, data + static_cast<std::size_t>(i) * 16, 8);
            const std::uint64_t nloop = tag & 0x7FFFu, flg = (tag >> 58) & 3u;
            std::uint64_t nreg = (tag >> 60) & 0xFu;
            if (!nreg) nreg = 16;
            h.eop = (tag >> 15) & 1u;
            h.left = flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
            h.mid_packet = true;
            ++i;
        } else {
            const std::uint32_t take = static_cast<std::uint32_t>(std::min<std::uint64_t>(h.left, qwc - i));
            h.left -= take;
            i += take;
        }
        if (!h.left && h.eop) {
            h.mid_packet = false;
            return i;
        }
    }
    return qwc;
}

void release(bool only_one) {
    Held &h = g_held;
    while (!h.pieces.empty() && (!h.masked || h.mid_packet)) {
        Piece &p = h.pieces.front();
        const std::uint8_t *at = p.data + static_cast<std::size_t>(p.done) * 16;
        const std::uint32_t n = packet_length(at, p.qwc - p.done);
        out(3, at, n, p.image);
        p.done += n;
        if (p.done >= p.qwc) h.pieces.pop_front();
        if (only_one && !h.mid_packet) break;
    }
}

}

#ifdef PS2_CHECK_REFS
void check_image(const std::uint8_t *data, std::uint32_t qwc, std::uint64_t print) {
    if (print_of(data, qwc * 16ull) != print && g_late_images.fetch_add(1) < 40) std::fprintf(stderr, "[late] frame %llu: image changed before it was read: %08X %u\n", static_cast<unsigned long long>(frame_count()), static_cast<unsigned>(data - g_ram), qwc);
}
void refs_report() { std::fprintf(stderr, "[refs] %u images changed before they were read\n", g_late_images.load()); }
#endif

void drop_held() {
    const bool masked = g_held.masked;
    g_held = Held{};
    g_held.masked = masked;
}

void start_over() {
    g_list_scan = Path{};
    for (Path &p : g_own_scan) p = Path{};
    gs::queue::render().post(gs::queue::kGifReset, 0, 0, nullptr, 0);
}

void reset() {
    g_stat = 0;
    if (hold_here()) drop_held();
    if (gs::queue::active()) {
        for (Path &p : g_scan) p = Path{};
        gs::queue::post(gs::queue::kGifReset, 0, 0, nullptr, 0);
        return;
    }
    render_reset();
}

void render_reset() {
    for (Path &p : g_paths) p = Path{};
}

bool render_registers(int path, const std::uint8_t *data, std::uint32_t qwc) {
#ifdef PS2_HW
    const auto *const w = reinterpret_cast<const std::uint32_t *>(data);
    const std::uint32_t count = w[0] & 0x7FFFu;
    if (w[1] != 0x10000000u || (w[2] & 15u) != 0xEu || w[0] & 0x3FFF0000u || count + 1 != qwc || !count || g_paths[path].active || !gs::fast::on()) return false;
    PS2_SPAN(g_drawing, kGif);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    ++g_tags[path][0];
#endif
    gs::g_state.q = 1.0f;
    gs::set_registers(data + 16, count);
    return true;
#else
    return false;
#endif
}

void render(int path, const std::uint8_t *data, std::uint32_t qwc) {
    PS2_SPAN(g_drawing, kGif);
#ifdef PS2_VITA
    if (gs::vita::started() && !g_paths[path].active)
        while (const std::uint32_t done = gs::vita::packet(data, qwc)) {
            data += static_cast<std::size_t>(done) * 16;
            qwc -= done;
            if (!qwc) return;
        }
#endif
#ifdef PS2_HW
    if (gs::fast::on() && !g_paths[path].active) {
        while (qwc > 1) {
            std::uint32_t w[4];
            std::memcpy(w, data, 16);
            const std::uint32_t count = w[0] & 0x7FFFu;
            if (w[1] != 0x10000000u || (w[2] & 15u) != 0xEu || w[0] & 0x3FFF0000u || count >= qwc || !count) break;
            ++g_tags[path][0];
            gs::g_state.q = 1.0f;
            gs::set_registers(data + 16, count);
            data += (static_cast<std::size_t>(count) + 1) * 16;
            qwc -= count + 1;
        }
        if (!qwc) return;
    }
    if (gs::fast::on() && !g_paths[path].active)
        while (const std::uint32_t done = gs::fast::packet(data, qwc)) {
            data += static_cast<std::size_t>(done) * 16;
            qwc -= done;
            if (!qwc) return;
        }
#endif
    GsSink sink{path};
    walk(g_paths[path], data, qwc, sink);
}

void transfer(int path, const std::uint8_t *data, std::uint32_t qwc) {
    Held &h = g_held;
    if (!hold_here()) {
        out(path, data, qwc, false);
        return;
    }
    if (h.flowing && !h.masked) {
        h.flowing = false;
        release(false);
    }
    if (path != 3) {
        out(path, data, qwc, g_by_name);
        return;
    }
    if (h.pieces.empty() && (!h.masked || h.mid_packet)) {
        std::uint32_t done = 0;
        while (done < qwc && (!h.masked || h.mid_packet)) done += packet_length(data + static_cast<std::size_t>(done) * 16, qwc - done);
        out(3, data, done, g_by_name);
        data += static_cast<std::size_t>(done) * 16;
        qwc -= done;
    }
    if (!qwc) return;
    Piece &p = h.pieces.emplace_back();
    p.qwc = qwc;
    p.image = g_by_name;
    if (!p.image) p.own.assign(data, data + static_cast<std::size_t>(qwc) * 16);
    p.data = p.image ? data : p.own.data();
}

bool transfer_registers(const std::uint8_t *data) {
    std::uint32_t w[4];
    std::memcpy(w, data, 16);
    const std::uint32_t count = w[0] & 0x7FFFu;
    if (w[0] >> 15 != 1 || w[1] != 0x10000000u || w[2] != 0xEu || count - 1 > 63 || !hold_here() || !gs::queue::active()) return false;
#ifdef PS2_HW
    if (!gs::strips::on()) return false;
#endif
    if (Held &h = g_held; h.flowing && !h.masked) {
        h.flowing = false;
        release(false);
    }
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    gs::strips::log_packet(data, count + 1);
#endif
    gs::queue::render().post(gs::queue::kGif, 1, count + 1, data, (count + 1) * 16);
    return true;
}

void transfer_image(int path, const std::uint8_t *data, std::uint32_t qwc) {
    g_by_name = true;
    transfer(path, data, qwc);
    g_by_name = false;
}

void scan_signals(int path, const std::uint8_t *data, std::uint32_t qwc) { scan(gs::queue::role() == gs::queue::Role::Vu ? g_own_scan[path] : g_scan[path], data, qwc); }

void lists_own(const std::uint8_t *from, std::uint32_t bytes) {
    g_own_from = from;
    g_own_bytes = bytes;
}

bool list_expects(std::uint32_t qwc) {
    const Path &p = g_own_scan[3];
    return p.active && p.flg >= 2 && p.nloop - p.loop >= qwc;
}

void list_data(const std::uint8_t *data, std::uint32_t qwc) {
    Path &p = g_own_scan[3];
    const bool image = p.active && p.flg >= 2 && p.nloop - p.loop >= qwc && qwc >= 8 && data >= g_ram && data + static_cast<std::size_t>(qwc) * 16 <= g_ram + kRamSize;
    scan(p, data, qwc);
    if (image && static_cast<std::size_t>(data - g_own_from) >= g_own_bytes && sent_before(data, qwc)) transfer_image(3, data, qwc);
    else transfer(3, data, qwc);
}

bool busy(int path) { return g_paths[path].active; }

void stats() {
    for (int p = 1; p < 4; ++p)
        std::fprintf(stderr, "[gif] path %d tags: packed %llu reglist %llu image %llu\n", p,
                     static_cast<unsigned long long>(g_tags[p][0]), static_cast<unsigned long long>(g_tags[p][1]),
                     static_cast<unsigned long long>(g_tags[p][2] + g_tags[p][3]));
}

std::uint32_t read(std::uint32_t a) {
    if ((a & 0xF0u) == 0x20u) return g_stat | ((g_stat & 2u) ? 16u << 24 : 0u);
    return 0;
}

void write(std::uint32_t a, std::uint32_t v) {
    if ((a & 0xF0u) == 0x00u && (v & 1u)) reset();
    if ((a & 0xF0u) == 0x10u) g_stat = (g_stat & ~1u) | (v & 1u);
}

void vif1_idle() {
    if (!hold_here()) {
        gs::queue::vu().post(gs::queue::kPath3Idle, 0, 0, nullptr, 0);
        return;
    }
    Held &h = g_held;
    h.flowing = false;
    if (!h.masked) release(false);
}

void set_path3_masked(bool masked) {
    if (gs::queue::role() != gs::queue::Role::Vu) g_stat = (g_stat & ~2u) | (masked ? 2u : 0u);
    static const bool trace = std::getenv("PS2_TRACE_PATH3") != nullptr;
    if (trace) std::fprintf(stderr, "[gif] path3 %s\n", masked ? "masked" : "unmasked");
    if (!hold_here()) return;
    Held &h = g_held;
    const bool was = h.masked;
    h.masked = masked;
    if (was && !masked && !h.pieces.empty()) {
        release(true);
        h.flowing = !h.pieces.empty();
    }
}

}

namespace ps2::gif {

void state(ps2::state::Stream &s) {
    s.tag("gif");
    s.pod(g_paths);
    s.pod(g_stat);
    s.pod(g_tags);
    s.pod(g_scan);
}

}
