#include "ps2/unpack.hpp"

#include "ps2/memory.hpp"

#include <algorithm>
#include <cstring>

namespace ps2::unpack {

namespace {

typedef std::uint32_t Word __attribute__((may_alias));
constexpr std::uint32_t kInput = 24, kOutput = 258 + 16 + 32;

std::uint32_t peek(std::uint32_t bit) {
    std::uint32_t v;
    std::memcpy(&v, g_ram + (bit >> 3), 4);
    return v >> (bit & 7u);
}
const Word *entry(std::uint32_t table, std::uint32_t k) { return reinterpret_cast<const Word *>(g_ram + ((table + k * 8) & (kRamSize - 8))) + 1; }
std::uint32_t ones(std::uint32_t n) { return (1u << n) - 1; }

void put(std::uint8_t *to, const std::uint8_t *from) {
    std::uint32_t v[2];
    std::memcpy(v, from, 8);
    std::memcpy(to, v, 8);
}

}

std::int32_t run(State &s, std::uint32_t from_end, std::uint32_t to_end, std::uint32_t window, std::uint32_t literals, std::uint32_t distances, std::uint32_t literal_mask, std::uint32_t distance_mask, std::int32_t budget) {
    if (s.from < 8 || s.more > 31 || from_end > kRamSize || to_end > kRamSize || s.from + kInput > from_end || s.to + kOutput > to_end || (window && window > kRamSize - 0x8000)) return 0;
    if (literals > kRamSize - 8 || literal_mask > 0x7FFFu || literals + literal_mask * 8 > kRamSize - 8) return 0;
    std::uint64_t before;
    std::memcpy(&before, g_ram + s.from - 8, 8);
    if (before >> (32 - s.more) != (static_cast<std::uint64_t>(s.high) << 32 | s.low)) return 0;

    std::uint32_t bit = s.from * 8 - 32 - s.more;
    const std::uint32_t last = (from_end - kInput) * 8;
    std::uint8_t *to = g_ram + s.to;
    const std::uint8_t *const to_last = g_ram + to_end - kOutput;
    const Word *const first = reinterpret_cast<const Word *>(g_ram + (literals & ~3u)) + 1;
    std::uint8_t *const ring = window ? g_ram + window : nullptr;
    std::uint32_t place = s.place;
    const std::int32_t all = budget;
    while (bit < last && to <= to_last && budget > 0) {
        std::uint32_t w = peek(bit);
        const Word *e = first + (w & literal_mask) * 2;
        std::uint32_t code = *e;
        if (code >> 24 == 16) {
            const std::uint8_t *const from = to;
            std::int32_t left = 25;
            do {
                *to++ = static_cast<std::uint8_t>(code);
                const std::uint32_t n = code >> 16 & 31u;
                bit += n, w >>= n, left -= static_cast<std::int32_t>(n);
                if (left < 15) break;
                code = first[(w & literal_mask) * 2];
            } while (code >> 24 == 16);
            budget -= static_cast<std::int32_t>(to - from) * 15;
            if (ring)
                for (const std::uint8_t *c = from; c != to; ++c) ring[place] = *c, place = (place + 1) & 0x7FFFu;
            continue;
        }
        std::uint32_t at = bit + (code >> 16 & 31u), kind = code >> 24;
        w >>= code >> 16 & 31u;
        while (kind > 16) {
            if (kind > 31) goto over;
            e = entry(e[-1], w & ones(kind - 16));
            code = *e, kind = code >> 24;
            at += code >> 16 & 31u, w >>= code >> 16 & 31u;
        }
        if (kind == 15) break;
        if (kind == 16) {
            const auto c = static_cast<std::uint8_t>(code);
            *to++ = c;
            if (ring) ring[place] = c, place = (place + 1) & 0x7FFFu;
            bit = at;
            budget -= 25;
            continue;
        }
        std::uint32_t n = (code & 0xFFFFu) + (w & ones(kind));
        at += kind;
        w = peek(at);
        e = entry(distances, w & distance_mask);
        code = *e, kind = code >> 24;
        at += code >> 16 & 31u, w >>= code >> 16 & 31u;
        while (kind > 16) {
            if (kind > 31) goto over;
            e = entry(e[-1], w & ones(kind - 16));
            code = *e, kind = code >> 24;
            at += code >> 16 & 31u, w >>= code >> 16 & 31u;
        }
        if (kind > 14 || n > 258) break;
        const std::uint32_t back = (code & 0xFFFFu) + (peek(at) & ones(kind));
        if (!ring) {
            const std::uint8_t *from = to - back;
            if (from < g_ram) break;
            std::uint8_t *const end = to + n;
            if (back >= 8) {
                do put(to, from), from += 8, to += 8;
                while (to < end);
                to = end;
            } else {
                do *to++ = *from++;
                while (to != end);
            }
        } else {
            std::uint32_t from = (place - back) & 0x7FFFu, left = n;
            if (back >= 8)
                for (; left >= 8 && std::max(from, place) <= 0x8000u - 8; left -= 8) {
                    put(to, ring + from), put(ring + place, to);
                    to += 8, from = (from + 8) & 0x7FFFu, place = (place + 8) & 0x7FFFu;
                }
            for (; left; --left) {
                const std::uint8_t c = ring[from];
                *to++ = c;
                ring[place] = c;
                from = (from + 1) & 0x7FFFu, place = (place + 1) & 0x7FFFu;
            }
        }
        bit = at + kind;
        budget -= 45 + static_cast<std::int32_t>(n / 2);
    }
over:
    const std::uint32_t next = (bit + 32 + 31) & ~31u;
    s.more = next - bit - 32;
    s.from = next / 8;
    std::memcpy(&before, g_ram + s.from - 8, 8);
    before >>= 32 - s.more;
    s.low = static_cast<std::uint32_t>(before), s.high = static_cast<std::uint32_t>(before >> 32);
    wrote(g_ram + s.to, static_cast<std::uint32_t>(to - g_ram) - s.to);
    if (window) wrote(ring, 0x8000);
    s.to = static_cast<std::uint32_t>(to - g_ram);
    s.place = place;
    return all - budget;
}

}
