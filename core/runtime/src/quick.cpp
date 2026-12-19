#include "ps2/cpu.hpp"
#include "ps2/ee.hpp"
#include "ps2/exact.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include "kernel.hpp"
#include "side.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ps2 {

namespace {
typedef std::uint32_t Word __attribute__((may_alias));
using ee::ram32, ee::NOTE;
std::uint32_t arg(int n) { return CPU.r[4 + n].w[0]; }
std::uint8_t *memory(std::uint32_t at, std::uint32_t bytes) {
    if (at >> 28 == 2 || at >> 28 == 3) at &= 0x0FFFFFFFu;
    if (at < kRamSize) return bytes <= kRamSize - at ? RAM + at : nullptr;
    const std::uint32_t pad = at - 0x70000000u;
    return pad < kScratchpadSize && bytes <= kScratchpadSize - pad ? SPR + pad : nullptr;
}
}

std::int32_t quick_copy() {
    const std::uint32_t n = arg(2);
    if (n < 24) return 0;
    std::uint8_t *const to = memory(arg(0), n);
    const std::uint8_t *const from = memory(arg(1), n);
    if (!to || !from || (to > from && to < from + n)) return 0;
    std::memmove(to, from, n);
    wrote(to, n);
    CPU.r[2].sd[0] = static_cast<std::int32_t>(arg(0));
    return static_cast<std::int32_t>(40 + n / 2);
}
std::int32_t quick_fill() {
    const std::uint32_t n = arg(2);
    if (n < 32) return 0;
    std::uint8_t *const to = memory(arg(0), n);
    if (!to) return 0;
    std::memset(to, static_cast<int>(arg(1) & 255u), n);
    wrote(to, n);
    CPU.r[2].sd[0] = static_cast<std::int32_t>(arg(0));
    return static_cast<std::int32_t>(40 + n / 4);
}

bool quick_letter(std::uint32_t reader, std::uint32_t stream_class, std::int32_t but) {
    if (reader >= kRamSize - 32 || reader & 3) return false;
    const std::uint32_t back = LD32(RAM + reader + 24);
    std::int32_t letter;
    if (back != LD32(RAM + reader + 20)) {
        if (back - 4 >= kRamSize - 4 || back & 3) return false;
        letter = static_cast<std::int32_t>(LD32(RAM + back - 4));
        if (letter == but) return false;
        ST32(RAM + reader + 24, back - 4);
    } else {
        const std::uint32_t stream = LD32(RAM + reader + 8);
        if (stream >= kRamSize - 256 || stream & 3 || LD32(RAM + stream + 4) != stream_class || LD32(RAM + stream + 0xE8)) return false;
        const std::uint32_t at = LD32(RAM + stream + 0xF4), from = LD32(RAM + stream + 0xEC);
        if (at >= LD32(RAM + stream + 0xF0) || from >= kRamSize || at >= kRamSize - from) return false;
        letter = RAM[from + at];
        if (letter == but) return false;
        ST32(RAM + stream + 0xF4, at + 1);
    }
    if (letter == '\n') ST32(RAM + reader + 4, LD32(RAM + reader + 4) + 1);
    CPU.r[2].sd[0] = letter;
    return true;
}

namespace {
std::int32_t replace(std::uint32_t count, const std::uint8_t *with, int letter) {
    const std::uint32_t string = arg(0), at = arg(1);
    if (string >= kRamSize - 4 || string & 3) return 0;
    const std::uint32_t text = LD32(RAM + string);
    if (text < 16 || text >= kRamSize || text & 3) return 0;
    std::uint8_t *const head = RAM + text - 16, *const to = RAM + text + at;
    const std::uint32_t old = LD32(head), room = LD32(head + 4);
    if (at > old || room > kRamSize - text || old > room || count > room) return 0;
    const std::uint32_t gone = std::min(arg(2), old - at), now = old - gone + count, rest = old - at - gone;
    if (LD32(head + 8) >= 2 || room < now + 1 || 2 * std::max<std::uint32_t>(now + 1, 16) < room) return 0;
    if (with && with < RAM + text + room && with + count > RAM + text) return 0;
    ST32(head + 12, 0u);
    if (rest && gone != count) std::memmove(to + count, to + gone, rest);
    if (count == 1) *to = static_cast<std::uint8_t>(with ? *with : letter);
    else if (with) std::memcpy(to, with, count);
    else std::memset(to, letter, count);
    if (count + rest) wrote(to, count + rest);
    ST32(head, now);
    CPU.r[2].sd[0] = static_cast<std::int32_t>(string);
    return static_cast<std::int32_t>(44 + (count + rest) / 2);
}
}
std::int32_t quick_replace() {
    const std::uint8_t *const with = memory(arg(3), CPU.r[8].w[0]);
    return with ? replace(CPU.r[8].w[0], with, 0) : 0;
}
std::int32_t quick_replace_same() { return replace(arg(3), nullptr, static_cast<std::int32_t>(CPU.r[8].w[0] & 255u)); }
namespace {
std::int32_t differ(const std::uint8_t *a, const std::uint8_t *b, std::uint32_t n) {
    for (; n; ++a, ++b, --n)
        if (*a != *b) return static_cast<std::int32_t>(*a) - static_cast<std::int32_t>(*b);
    return 0;
}
}
std::int32_t quick_differ() {
    const std::uint8_t *const a = memory(arg(0), arg(2)), *const b = memory(arg(1), arg(2));
    if (!a || !b || arg(2) > 4096) return 0;
    const std::int32_t d = differ(a, b, arg(2));
    CPU.r[2].sd[0] = d;
    return static_cast<std::int32_t>(d ? 20 : 20 + arg(2) * 2);
}
std::int32_t quick_compare() {
    const std::uint32_t one = arg(0), other = arg(1), from = arg(2), most = arg(3);
    if (one >= kRamSize - 4 || other >= kRamSize - 4 || (one | other) & 3) return 0;
    const std::uint32_t a = LD32(RAM + one), b = LD32(RAM + other);
    if (a < 16 || b < 16 || a >= kRamSize || b >= kRamSize || (a | b) & 3) return 0;
    const std::uint32_t of_a = LD32(RAM + a - 16), of_b = LD32(RAM + b - 16);
    if (from > of_a || of_a > kRamSize - a || of_b > kRamSize - b) return 0;
    const std::uint32_t n = std::min(std::min(of_a - from, most), of_b);
    std::int32_t d = differ(RAM + a + from, RAM + b, n);
    if (!d && n != most) d = static_cast<std::int32_t>(of_a - from - of_b);
    CPU.r[2].sd[0] = d;
    return 50;
}
std::int32_t quick_length() {
    const std::uint32_t at = arg(0);
    if (at >= kRamSize) return 0;
    const void *const end = std::memchr(RAM + at, 0, std::min<std::uint32_t>(kRamSize - at, 4096));
    if (!end) return 0;
    const auto n = static_cast<std::int32_t>(static_cast<const std::uint8_t *>(end) - (RAM + at));
    CPU.r[2].sd[0] = n;
    return 24 + n / 4;
}

std::atomic<bool> g_less_detail{false};
std::int32_t quick_detail() {
    const std::uint32_t object = arg(0);
    if (object >= kRamSize - 8 || (object & 3u)) return 0;
    const std::uint32_t car = LD32(RAM + object + 4);
    if (car >= kRamSize - 0x94 || (car & 3u)) return 0;
    const auto wanted = static_cast<std::int32_t>(LD32(RAM + car + 0x8C));
    const float size = std::bit_cast<float>(CPU.f[12]), most = std::bit_cast<float>(LD32(RAM + car + 0x90));
    const bool less = g_less_detail.load(std::memory_order_relaxed);
    CPU.r[2].sd[0] = wanted >= 0 ? wanted : size > (less && most > 150.0f ? most * 1.25f : most) ? 0 : size > most * (less ? 0.55f : 0.33f) ? 1 : 2;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const bool tell = std::getenv("PS2_DETAIL_TELL"); tell) std::fprintf(stderr, "[detail] frame %llu: car %08X size %.1f of %.1f, wanted %d: %d\n", static_cast<unsigned long long>(frame_count()), car, static_cast<double>(size), static_cast<double>(most), wanted, static_cast<int>(CPU.r[2].sd[0]));
#endif
    return 14;
}

std::int32_t quick_lock() { return kernel::quick_lock(CPU, RAM, arg(1)); }
std::int32_t quick_unlock() { return kernel::quick_unlock(CPU, RAM, arg(1)); }
std::int32_t quick_lock_plain() { return kernel::quick_lock(CPU, RAM, false); }
std::int32_t quick_unlock_plain() { return kernel::quick_unlock(CPU, RAM, false); }

std::uint32_t quick_search(std::uint32_t node, std::uint32_t end, std::uint32_t value, std::int32_t &cost) {
    std::uint8_t *const ram = RAM;
    const auto at = [ram](std::uint32_t a) { return *reinterpret_cast<const Word *>(ram + (a & (kRamSize - 4))); };
    static std::uint32_t known[4096];
    const auto in_tree = [&](std::uint32_t n) {
        for (int k = 0; k < 64; ++k) {
            const std::uint32_t up = at(n + 4);
            if (up == end) return at(end + 4) == n;
            if (at(up + 8) != n && at(up + 12) != n) return false;
            n = up;
        }
        return false;
    };
    if (const std::uint32_t n = known[value & 4095u]; n && at(n + 20) == value && in_tree(n)) {
        cost += 200;
        return n;
    }
    std::uint32_t n = node;
    for (int k = 0; k < 100000 && n != end; ++k) {
        const std::uint32_t v = at(n + 20);
        known[v & 4095u] = n;
        if (v == value) {
            cost += 60 + k * 12;
            return n;
        }
        if (std::uint32_t r = at(n + 12)) {
            while (const std::uint32_t l = at(r + 8)) r = l;
            n = r;
        } else {
            std::uint32_t up = at(n + 4);
            while (n == at(up + 12)) n = up, up = at(up + 4);
            if (at(n + 12) != up) n = up;
        }
    }
    return node;
}

namespace {
struct Order {
    static constexpr std::uint32_t kMost = 32;
    std::uint32_t cost = 0, links = 0;
    struct Link { std::uint32_t at, now; } link[2 + 2 * kMost];
    bool look(std::uint8_t *ram, std::uint32_t list) {
        const auto at = [ram](std::uint32_t a) { return *reinterpret_cast<const Word *>(ram + a); };
        const auto good = [](std::uint32_t a, std::uint32_t bytes) { return !(a & 3u) && a < kRamSize - bytes; };
        links = 0, cost = 11;
        if (!good(list, 64)) return false;
        const std::uint32_t n = at(list), cars = at(list + 8);
        if (n > kMost || (n && !good(cars, kMost * 4))) return false;
        std::uint32_t car[kMost];
        std::int8_t place[kMost];
        for (std::uint32_t k = 0; k < n; ++k) {
            const std::uint32_t c = at(cars + k * 4);
            if (!good(c, 64)) return false;
            const std::uint32_t body = at(c + 24);
            if (!good(body, 1600)) return false;
            const auto mine = static_cast<std::int8_t>(ram[body + 1459]);
            std::uint32_t i = k;
            for (; i && mine < place[i - 1]; --i) car[i] = car[i - 1], place[i] = place[i - 1];
            car[i] = c, place[i] = mine;
            cost += 24 + i * 7;
        }
        const auto wants = [&](std::uint32_t a, std::uint32_t now) { if (at(a) != now) link[links++] = {a, now}; };
        wants(list + 20, n ? car[0] : 0), wants(list + 24, n ? car[n - 1] : 0);
        for (std::uint32_t k = 0; k < n; ++k) wants(car[k] + 12, k ? car[k - 1] : 0), wants(car[k] + 16, k + 1 < n ? car[k + 1] : 0);
        return true;
    }
};
}
std::int32_t quick_order() {
    Order o;
    if (!o.look(RAM, arg(0))) return 0;
    if (o.links && side::is(CPU)) {
        if (!side::alone(CPU)) return -1;
        o.look(RAM, arg(0));
    }
    for (std::uint32_t k = 0; k < o.links; ++k) *reinterpret_cast<Word *>(RAM + o.link[k].at) = o.link[k].now, wrote(RAM + o.link[k].at, 4);
    return static_cast<std::int32_t>(o.cost);
}
bool quick_order_differs() {
    Order o;
    return o.look(RAM, arg(0)) && o.links;
}
std::uint32_t quick_take(std::uint32_t at) {
    Word *const w = reinterpret_cast<Word *>(RAM + at);
    if (!*w) return 0;
    const std::uint32_t v = __atomic_exchange_n(w, 0u, __ATOMIC_RELAXED);
    wrote(w, 4);
    return v;
}

First first_start(std::uint16_t &buttons) {
    static std::uint64_t began = 0, changed = 0, pressed = 0;
    static std::uint32_t was = 0, before = 0;
    static unsigned times = 0;
    Word n;
    std::memcpy(&n, g_ram + 0x00619278, 4);
    const std::uint64_t now = frame_count();
    if (!began) began = now;
    if (n != was) was = n, changed = now;
    buttons = 0;
    const bool there = times && n >= before + 7 && now - changed >= 2, lost = now - began > 1800 || (times && now - pressed > 240);
    if (there || lost) {
        std::fprintf(stderr, "[mc] frame %llu: %s\n", static_cast<unsigned long long>(now), there ? "the driver can type his name" : "the question about the new card did not come as expected");
        return First::over;
    }
    if (n >= 5 && now - changed >= 40 && times < 5 && (!times || n < before + 3)) before = n, pressed = now, ++times;
    if (times && now - pressed < 4) buttons = 1u << 14;
    return n >= 3 ? First::hidden : First::on_its_way;
}

void name_driver(const char *name) {
    static constexpr char kNobody[11] = "Llllllllll";
    Word data;
    std::memcpy(&data, g_ram + 0x00622F4C, 4);
    if (data < 0x00100000u || data >= kRamSize - 0x400u) return;
    std::uint8_t *const at = g_ram + data + 0x350;
    if (std::memcmp(at, kNobody, sizeof kNobody) || !name || !*name) return;
    char to[sizeof kNobody] = {};
    for (std::size_t k = 0; k + 1 < sizeof to && name[k]; ++k) to[k] = name[k];
    std::memcpy(at, to, sizeof to);
    wrote(at, sizeof to);
    std::fprintf(stderr, "[mc] frame %llu: the driver on the new card is called %s\n", static_cast<unsigned long long>(frame_count()), to);
}

void real_constants() {
    static constexpr std::uint32_t kThere[] = {0x006956B8, 0x0069F3B8, 0x0069F3BC, 0x006A0344, 0x006A0348, 0x006A05D0, 0x006A14C0, 0x006A14C4, 0x006A14DC, 0x006A1628, 0x006A162C, 0x006A1630,
                                               0x006A2364, 0x006A28A0, 0x006A2918, 0x006A29D4, 0x006A3620, 0x006A396C, 0x006A39F4, 0x006A39F8, 0x006AB060, 0x006AB064, 0x006AF790};
    for (const std::uint32_t at : kThere) {
        Word v;
        std::memcpy(&v, g_ram + at, 4);
        if ((v & 0x7FFFFFFFu) != 0x7FFFFFFFu) continue;
        v &= 0xFF7FFFFFu;
        std::memcpy(g_ram + at, &v, 4);
    }
}

std::int32_t quick_code(bool decode, std::uint32_t factors, std::uint32_t backwards, std::uint32_t sums) {
    const std::uint32_t n = arg(2);
    std::uint8_t *const to = memory(arg(0), n);
    const std::uint8_t *const from = memory(arg(1), n);
    if (!n || !to || !from) return 0;
    const std::uint8_t *const mirror = RAM + backwards;
    const auto *const factor = reinterpret_cast<const Word *>(RAM + factors), *const table = reinterpret_cast<const Word *>(RAM + sums);
    const auto sum = [&](const std::uint8_t *p) {
        std::uint32_t v = ~0u;
        for (std::uint32_t i = 0; i < n; ++i) v = table[(v ^ p[i]) & 255u] ^ v >> 8;
        return (~v & 0xFFFFFFu) | static_cast<std::uint32_t>(p[0]) << 24;
    };
    const std::uint32_t key = decode ? arg(3) : sum(from);
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    if (static const bool tell = std::getenv("PS2_CODE_TELL"); tell) std::fprintf(stderr, "[code] %s %u bytes from %08X to %08X, key %08X, ra %08X\n", decode ? "read" : "written", n, arg(1), arg(0), key, CPU.r[31].w[0]);
#endif
    std::uint32_t x = (key & 0xFFFFFFu) | 0x3F000000u;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t in = from[i], out = (in ^ x ^ x >> 8 ^ x >> 16) & 255u;
        to[i] = static_cast<std::uint8_t>(out);
        const std::uint32_t turned = static_cast<std::uint32_t>(mirror[x & 255u]) << 16 | static_cast<std::uint32_t>(mirror[x >> 8 & 255u]) << 8 | mirror[x >> 16 & 255u];
        x = exact::div(exact::mul(factor[decode ? in : out], x), 0x3F000000u | turned);
    }
    wrote(to, n);
    CPU.r[2].sd[0] = static_cast<std::int32_t>(decode ? sum(to) == key : key);
    return static_cast<std::int32_t>(60 + n * 74);
}

}
