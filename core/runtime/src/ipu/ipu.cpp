#include "ipu.hpp"

#include "blocks.hpp"
#include "film.hpp"
#include "tables.hpp"
#include "../dmac.hpp"
#include "../hw.hpp"
#include "../spans.hpp"

#include "ps2/memory.hpp"
#include "ps2/state.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace ps2::ipu {

namespace {

using namespace tables;

struct NeedData {};
struct BadCode {};

constexpr std::uint32_t kEcd = 0x4000u, kScd = 0x8000u, kReset = 0x40000000u;
constexpr std::size_t kFifoBytes = 128;

constexpr std::uint8_t kDefaultIntra[64] = {
    8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83,
};

constexpr std::uint8_t kNonLinearScale[32] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  10, 12, 14, 16, 18, 20, 22,
                                              24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112};

struct Entry {
    std::uint8_t length = 0;
    std::uint32_t value = 0;
};

struct Lookup {
    unsigned bits = 0;
    std::vector<Entry> entries;
};

struct DctEntry {
    std::uint8_t length = 0;
    std::uint8_t run = 0;
    std::int16_t level = 0;
};

struct DctLookup {
    unsigned bits = 0;
    std::vector<DctEntry> entries;
};

template <std::size_t N>
Lookup build(const Vlc (&table)[N]) {
    Lookup l;
    for (const Vlc &e : table) l.bits = std::max<unsigned>(l.bits, e.length);
    l.entries.resize(std::size_t{1} << l.bits);
    for (const Vlc &e : table) {
        const unsigned shift = l.bits - e.length;
        for (std::uint32_t i = 0; i < (1u << shift); ++i) l.entries[(static_cast<std::uint32_t>(e.code) << shift) | i] = {e.length, e.value};
    }
    return l;
}

template <std::size_t N>
DctLookup build(const Dct (&table)[N]) {
    DctLookup l;
    for (const Dct &e : table) l.bits = std::max<unsigned>(l.bits, e.length);
    l.entries.resize(std::size_t{1} << l.bits);
    for (const Dct &e : table) {
        const unsigned shift = l.bits - e.length;
        for (std::uint32_t i = 0; i < (1u << shift); ++i) l.entries[(static_cast<std::uint32_t>(e.code) << shift) | i] = {e.length, e.run, e.level};
    }
    return l;
}

struct Tables {
    Lookup mbai = build(kMbAddressIncrement), mb_i = build(kMbTypeI), mb_p = build(kMbTypeP), mb_b = build(kMbTypeB);
    Lookup motion = build(kMotionCode), dmv = build(kDmVector), dc_luma = build(kDcSizeLuma), dc_chroma = build(kDcSizeChroma);
    Lookup cbp = build(kCodedBlockPattern);
    DctLookup dct0 = build(kDctTable0), dct1 = build(kDctTable1);
};

const Tables &tables() {
    static const Tables t;
    return t;
}

enum Command : int { kBclr, kIdec, kBdec, kVdec, kFdec, kSetiq, kSetvq, kCsc, kPack, kSetth };

std::vector<std::uint8_t> g_in;
std::size_t g_bit = 0;
std::vector<std::uint8_t> g_out;
std::size_t g_out_pos = 0;

std::uint32_t g_ctrl = 0, g_result = 0, g_command = 0;
int g_last = -1;
bool g_busy = false, g_decoding = false, g_interrupt = true, g_starved = false;
int g_phase = 0;
std::uint32_t g_qsc = 0, g_count = 0;
bool g_first = true;
std::uint8_t g_intra_iq[64], g_nonintra_iq[64];
std::uint16_t g_vqclut[16];
std::uint16_t g_th0 = 0, g_th1 = 0;
std::int16_t g_dc[3];
std::uint64_t g_commands[16], g_stalls = 0, g_out_qwords = 0;

bool pull() {
    std::uint8_t q[16];
    if (!dmac::ipu_pull(q)) return false;
    g_in.insert(g_in.end(), q, q + 16);
    return true;
}

bool have(std::size_t bits) {
    while (g_in.size() * 8 < g_bit + bits)
        if (!pull()) return false;
    return true;
}

std::size_t available() { return g_in.size() * 8 > g_bit ? g_in.size() * 8 - g_bit : 0; }

std::uint32_t bits_at(std::size_t bit, unsigned n) {
    if (!n) return 0;
    std::uint64_t v = 0;
    const std::size_t byte = bit >> 3;
    if (byte + 8 <= g_in.size()) {
        std::memcpy(&v, g_in.data() + byte, 8);
        return static_cast<std::uint32_t>((__builtin_bswap64(v) << (bit & 7u)) >> (64 - n));
    }
    for (std::size_t i = 0; i < 8; ++i) v = (v << 8) | (byte + i < g_in.size() ? g_in[byte + i] : 0u);
    return static_cast<std::uint32_t>((v << (bit & 7u)) >> (64 - n));
}

std::uint32_t peek(unsigned n) {
    if (!have(n)) throw NeedData{};
    return bits_at(g_bit, n);
}

std::uint32_t get(unsigned n) {
    const std::uint32_t v = peek(n);
    g_bit += n;
    return v;
}

void skip(unsigned n) {
    if (!have(n)) throw NeedData{};
    g_bit += n;
}

std::uint32_t peek_soft(unsigned n, std::size_t &avail) {
    have(n);
    avail = available();
    return bits_at(g_bit, n);
}

std::uint32_t decode(const Lookup &l) {
    std::size_t avail;
    const Entry &e = l.entries[peek_soft(l.bits, avail)];
    if (!e.length) {
        if (avail < l.bits) throw NeedData{};
        throw BadCode{};
    }
    if (e.length > avail) throw NeedData{};
    g_bit += e.length;
    return e.value;
}

std::uint32_t peek_now() {
    const unsigned n = static_cast<unsigned>(std::min<std::size_t>(32, available()));
    return n ? bits_at(g_bit, n) << (32 - n) : 0u;
}

void commit() {
    const std::size_t drop = std::min(g_bit / 128 * 16, g_in.size() / 16 * 16);
    g_in.erase(g_in.begin(), g_in.begin() + static_cast<std::ptrdiff_t>(drop));
    g_bit -= drop * 8;
}

void top_up() {
    while (g_in.size() < kFifoBytes && pull()) {}
}

unsigned dc_precision() { return (g_ctrl >> 16) & 3u; }
bool alternate_scan() { return g_ctrl & 0x100000u; }
bool intra_vlc_one() { return g_ctrl & 0x200000u; }
bool nonlinear_q() { return g_ctrl & 0x400000u; }
bool mpeg1() { return g_ctrl & 0x800000u; }
unsigned picture_type() { return (g_ctrl >> 24) & 7u; }

int read_dc_diff(int channel) {
    const unsigned size = decode(channel ? tables().dc_chroma : tables().dc_luma) & 0xFFFFu;
    if (!size) return 0;
    const int v = static_cast<int>(get(size));
    return v < (1 << (size - 1)) ? v + 1 - (1 << size) : v;
}

bool read_coefficient(const DctLookup &l, int &run, int &level) {
    std::size_t avail;
    const DctEntry &e = l.entries[peek_soft(l.bits, avail)];
    if (!e.length) {
        if (avail < l.bits) throw NeedData{};
        throw BadCode{};
    }
    if (e.length > avail) throw NeedData{};
    g_bit += e.length;
    if (e.run == kEscape) {
        run = static_cast<int>(get(6));
        if (mpeg1()) {
            int v = static_cast<int>(get(8));
            if (v == 0) v = static_cast<int>(get(8));
            else if (v == 128) v = static_cast<int>(get(8)) - 256;
            else if (v > 128) v -= 256;
            level = v;
        } else {
            const int v = static_cast<int>(get(12));
            level = v & 0x800 ? v - 0x1000 : v;
        }
        return true;
    }
    run = e.run;
    level = get(1) ? -e.level : e.level;
    return true;
}

void decode_block(std::int16_t *out, int channel, bool intra, std::uint32_t qsc) {
    int coef[64] = {};
    int index = 0;
    const DctLookup &table = intra && intra_vlc_one() ? tables().dct1 : tables().dct0;
    const bool table_one = &table == &tables().dct1;
    if (intra) {
        g_dc[channel] = static_cast<std::int16_t>(g_dc[channel] + read_dc_diff(channel));
        coef[0] = g_dc[channel];
        index = 1;
    } else if (peek(1)) {
        coef[0] = get(2) & 1u ? -1 : 1;
        index = 1;
    }
    for (;;) {
        if (index) {
            if (table_one ? peek(4) == 6u : peek(2) == 2u) {
                skip(table_one ? 4 : 2);
                break;
            }
        }
        int run = 0, level = 0;
        read_coefficient(table, run, level);
        index += run;
        if (index >= 64) throw BadCode{};
        coef[index++] = level;
    }
    const std::uint8_t *scan = alternate_scan() ? kAlternate : kZigzag;
    const std::uint8_t *weights = intra ? g_intra_iq : g_nonintra_iq;
    const int scale = mpeg1() || !nonlinear_q() ? static_cast<int>(qsc) * 2 : kNonLinearScale[qsc & 31u];
    blocks::Block f{};
    int sum = 0;
    for (int k = 0; k < 64; ++k) {
        const int v = coef[k];
        const int r = scan[k];
        int x;
        if (intra && k == 0) {
            x = v * (8 >> dc_precision());
        } else {
            if (!v) continue;
            const int sign = v > 0 ? 1 : -1;
            x = intra ? (v * weights[r] * scale * 2) / 32 : ((2 * v + sign) * weights[r] * scale) / 32;
            if (mpeg1() && x && !(x & 1)) x -= sign;
        }
        x = std::clamp(x, -2048, 2047);
        f.f[(r >> 3) | ((r & 7) << 3)] = static_cast<std::int16_t>(x);
        sum += x;
    }
    if (!mpeg1() && !(sum & 1)) f.f[63] ^= 1;
    f.places = 63;
    blocks::raw(f, out);
}

void decode_macroblock(std::int16_t *raw, bool intra, bool field, bool dc_reset, std::uint32_t qsc) {
    const unsigned cbp = intra ? 0x3Fu : decode(tables().cbp) & 0xFFu;
    if (dc_reset) g_dc[0] = g_dc[1] = g_dc[2] = static_cast<std::int16_t>(128 << dc_precision());
    std::int16_t blocks[6][64] = {};
    for (int b = 0; b < 6; ++b)
        if (cbp & (32u >> b)) decode_block(blocks[b], b < 4 ? 0 : b - 3, intra, qsc);
    for (int i = 0; i < 8; ++i) {
        const int top = field ? 2 * i : i, bottom = field ? 2 * i + 1 : i + 8;
        std::memcpy(raw + top * 16, blocks[0] + i * 8, 16);
        std::memcpy(raw + top * 16 + 8, blocks[1] + i * 8, 16);
        std::memcpy(raw + bottom * 16, blocks[2] + i * 8, 16);
        std::memcpy(raw + bottom * 16 + 8, blocks[3] + i * 8, 16);
    }
    std::memcpy(raw + 256, blocks[4], 128);
    std::memcpy(raw + 320, blocks[5], 128);
}

void convert(const std::uint8_t *raw, bool rgb16) {
    alignas(16) std::uint8_t pixels[1024];
    if (rgb16) blocks::colour16(raw, pixels, g_th0, g_th1);
    else blocks::colour32(raw, pixels, 64, g_th0, g_th1);
    g_out.insert(g_out.end(), pixels, pixels + (rgb16 ? 512 : 1024));
}

void emit_raw16(const std::int16_t *raw) {
    const auto *bytes = reinterpret_cast<const std::uint8_t *>(raw);
    g_out.insert(g_out.end(), bytes, bytes + 768);
}

bool start_code_follows() {
    std::size_t avail;
    const std::uint32_t next = peek_soft(8, avail);
    return avail >= 8 && next == 0;
}

template <typename F>
bool atomic(F &&body) {
    const std::size_t bit = g_bit;
    std::int16_t dc[3];
    std::memcpy(dc, g_dc, sizeof dc);
    const std::size_t out = g_out.size();
    try {
        body();
        return true;
    } catch (const NeedData &) {
        ++g_stalls;
        g_bit = bit;
        std::memcpy(g_dc, dc, sizeof dc);
        g_out.resize(out);
        return false;
    }
}

struct Run {
    const std::uint8_t *at = nullptr;
    std::uint32_t bytes = 0;
};

bool stretch(Run &r, std::uint32_t need) {
    const std::size_t taken = g_in.size();
    need += static_cast<std::uint32_t>(g_bit / 8);
    if (taken % 16 || taken > 1024) return false;
    const std::uint8_t *next;
    const std::uint32_t ahead = dmac::ipu_ahead(next);
    if (next && taken + ahead >= need && next >= g_ram + taken && next < g_ram + kRamSize && !std::memcmp(next - taken, g_in.data(), taken)) {
        r = {next - taken, static_cast<std::uint32_t>(taken) + ahead};
        return true;
    }
    static std::uint8_t patched[8192 + 16];
    if (taken) std::memcpy(patched, g_in.data(), taken);
    const std::uint32_t n = static_cast<std::uint32_t>(taken) + dmac::ipu_copy(patched + taken, 8192 - static_cast<std::uint32_t>(taken));
    r = {patched, n};
    return n >= need;
}

void used(std::uint32_t bit) {
    const std::uint32_t over = bit / 128, taken = static_cast<std::uint32_t>(g_in.size() / 16);
    if (over <= taken) {
        g_in.erase(g_in.begin(), g_in.begin() + static_cast<std::ptrdiff_t>(over) * 16);
    } else {
        g_in.clear();
        dmac::ipu_skip(over - taken);
    }
    g_bit = bit - over * 128;
    top_up();
}

constexpr std::uint32_t kMacroblockRoom = 1280;

const blocks::Short<11> kAddress = blocks::shorts<11>(kMbAddressIncrement), kMotion = blocks::shorts<11>(kMotionCode);
const blocks::Short<2> kKindI = blocks::shorts<2>(kMbTypeI);
const blocks::Short<6> kKindP = blocks::shorts<6>(kMbTypeP), kKindB = blocks::shorts<6>(kMbTypeB);
const blocks::Short<9> kPattern = blocks::shorts<9>(kCodedBlockPattern), kSizeLuma = blocks::shorts<9>(kDcSizeLuma);
const blocks::Short<10> kSizeChroma = blocks::shorts<10>(kDcSizeChroma);

struct Decoder {
    blocks::Quantiser intra, other;
    const blocks::Coefficients *intra_table;
    int dc_shift;
    std::int16_t *dc = g_dc;
    Decoder() : Decoder(alternate_scan(), intra_vlc_one(), static_cast<int>(dc_precision()), g_intra_iq, g_nonintra_iq) {}
    Decoder(bool alternate, bool one, int precision, const std::uint8_t *intra_iq, const std::uint8_t *other_iq) {
        const std::uint8_t *const scan = alternate ? kAlternate : kZigzag;
        intra.set(scan, intra_iq);
        other.set(scan, other_iq);
        intra_table = one ? &blocks::kTableOne : &blocks::kTableZero;
        dc_shift = 3 - precision;
    }
    static int scale(std::uint32_t qsc) { return nonlinear_q() ? kNonLinearScale[qsc & 31u] : static_cast<int>(qsc) * 2; }
    template <typename Sink>
    bool block(blocks::Bits &in, Sink &to, int channel, bool is_intra, int by) const {
        if (is_intra) {
            const std::uint32_t w = in.window();
            const blocks::Code size = channel ? kSizeChroma.entry[w >> 22] : kSizeLuma.entry[w >> 23];
            if (!size.length) return false;
            in.bit += size.length;
            if (size.level) {
                const int n = size.level, v = static_cast<int>(in.get(static_cast<unsigned>(n)));
                dc[channel] = static_cast<std::int16_t>(dc[channel] + (v < (1 << (n - 1)) ? v + 1 - (1 << n) : v));
            }
            const int x = std::clamp(dc[channel] << dc_shift, -2048, 2047);
            to.put(0, x);
            return blocks::read_block<true>(in, to, *intra_table, intra, by, 1, static_cast<std::uint32_t>(x));
        }
        const std::uint32_t w = in.window();
        if (w >> 31) {
            in.bit += 2;
            const bool below = w & 0x40000000u;
            const std::uint32_t x = std::min<std::uint32_t>((3u * other.weight[0] * static_cast<std::uint32_t>(by)) >> 5, 2047u + below);
            to.put(0, below ? -static_cast<int>(x) : static_cast<int>(x));
            return blocks::read_block<false>(in, to, blocks::kTableZero, other, by, 1, x);
        }
        return blocks::read_block<false>(in, to, blocks::kTableZero, other, by, 0, 0);
    }
};

blocks::Block g_block;

bool run_bdec_fast(std::uint32_t cmd) {
    Run r;
    if (mpeg1() || !g_out.empty() || !stretch(r, kMacroblockRoom)) return false;
    blocks::Bits in{r.at, static_cast<std::uint32_t>(g_bit) + (cmd & 0x3Fu)};
    const bool is_intra = (cmd >> 27) & 1u, field = (cmd >> 25) & 1u;
    std::uint32_t pattern = 63;
    if (!is_intra) {
        const blocks::Code c = kPattern.entry[in.peek(9)];
        if (!c.length) return false;
        in.bit += c.length;
        pattern = static_cast<std::uint32_t>(c.level) & 0xFFu;
    }
    std::int16_t dc[3];
    std::memcpy(dc, g_dc, sizeof dc);
    if ((cmd >> 26) & 1u) g_dc[0] = g_dc[1] = g_dc[2] = static_cast<std::int16_t>(128 << dc_precision());
    const Decoder d;
    const int by = Decoder::scale((cmd >> 16) & 0x1Fu);
    alignas(16) std::int16_t out[384], one[64];
    std::memset(out, 0, sizeof out);
    for (int b = 0; b < 6; ++b) {
        if (!(pattern & (32u >> b))) continue;
        blocks::Direct to{g_block};
        if (!d.block(in, to, b < 4 ? 0 : b - 3, is_intra, by)) {
            std::memset(g_block.f, 0, sizeof g_block.f);
            std::memcpy(g_dc, dc, sizeof dc);
            return false;
        }
        blocks::raw(g_block, b < 4 ? one : out + 256 + (b - 4) * 64);
        if (b < 4)
            for (int y = 0; y < 8; ++y) std::memcpy(out + (field ? 2 * y + (b >> 1) : y + (b >> 1) * 8) * 16 + (b & 1) * 8, one + y * 8, 16);
    }
    std::uint8_t *to;
    if (dmac::ipu_room(to) >= 48 && to >= g_spr && to + 768 <= g_spr + kScratchpadSize) {
        std::memcpy(to, out, 768);
        dmac::ipu_wrote(48);
        g_out_qwords += 48;
    } else {
        emit_raw16(out);
    }
    used(in.bit);
    return true;
}

constexpr std::uint32_t kNewer = 0x654D70u, kOlder = 0x654D74u, kCurrent = 0x654D7Cu, kWidth = 0x654D80u, kHeight = 0x654D84u, kType = 0x654DA0u, kRanges = 0x654DA8u, kStructure = 0x654DB8u, kPlain = 0x654DC0u, kJob = 0x654DC8u;
std::uint32_t get32(std::uint32_t a) { return load<std::uint32_t>(g_ram + a); }
void put32(std::uint32_t a, std::uint32_t v) { store<std::uint32_t>(g_ram + a, v), note(g_ram + a); }

std::uint32_t run_csc_film(bool rgb16, bool &later) {
    if (!film::on() || !g_out.empty() || (g_bit & 7u)) return 0;
    const std::uint32_t taken = static_cast<std::uint32_t>(g_in.size()), from = static_cast<std::uint32_t>(g_bit / 8);
    const std::uint8_t *next;
    const std::uint32_t ahead = dmac::ipu_ahead(next);
    if (!next || next < g_ram + taken || next + ahead > g_ram + kRamSize || !film::has(next - taken + from)) return 0;
    const std::uint8_t *const first = next - taken;
    std::uint8_t *to;
    const std::uint32_t room = dmac::ipu_room(to), n = std::min({g_count, (taken + ahead - from) / 384, room / 64});
    later = !room;
    if (later) return 0;
    if (!rgb16 && n && to >= g_ram && to + static_cast<std::size_t>(n) * 1024 <= g_ram + kRamSize && film::keep(first + from, to, n, get32(kWidth), get32(kHeight), g_th0, g_th1)) {
        used(static_cast<std::uint32_t>(g_bit) + n * 384 * 8);
        dmac::ipu_wrote(n * 64);
        g_out_qwords += n * 64;
        return n;
    }
    film::restore(first + from);
    std::memcpy(g_in.data(), first, taken);
    return 0;
}

std::uint32_t run_csc_fast(bool rgb16) {
    Run r;
    std::uint8_t *to;
    const std::uint32_t room = dmac::ipu_room(to), each = rgb16 ? 512 : 1024;
    if (!g_out.empty() || (g_bit & 7u) || !room || !stretch(r, 384)) return 0;
    const std::uint32_t from = static_cast<std::uint32_t>(g_bit / 8);
    const std::uint32_t n = std::min({g_count, (r.bytes - from) / 384, room * 16 / each});
    if (!n || to < g_ram || to + static_cast<std::size_t>(n) * each > g_ram + kRamSize) return 0;
    for (std::uint32_t k = 0; k < n; ++k) {
        const std::uint8_t *const in = r.at + from + static_cast<std::size_t>(k) * 384;
#ifdef __ARM_NEON
        for (int line = 384; line < 768; line += 32) __builtin_prefetch(in + line);
#endif
        if (rgb16) blocks::colour16(in, to + static_cast<std::size_t>(k) * each, g_th0, g_th1);
        else blocks::colour32(in, to + static_cast<std::size_t>(k) * each, 64, g_th0, g_th1);
    }
    used(static_cast<std::uint32_t>(g_bit) + n * 384 * 8);
    dmac::ipu_wrote(n * each / 16);
    g_out_qwords += n * each / 16;
    return n;
}

void run_idec_fast(bool dtd, bool rgb16) {
    if (mpeg1()) return;
    const Decoder d;
    const std::uint32_t each = rgb16 ? 512 : 1024;
    for (bool over = false; !over;) {
        Run r;
        if (!stretch(r, kMacroblockRoom)) return;
        blocks::Bits in{r.at, static_cast<std::uint32_t>(g_bit)};
        std::uint32_t good = in.bit;
        over = true;
        while (good + kMacroblockRoom * 8 <= r.bytes * 8) {
            if (g_phase == 2) {
                if (!in.peek(8)) break;
                blocks::Code c;
                do {
                    c = kAddress.entry[in.peek(11)];
                    in.bit += c.length;
                } while (c.length && c.level >= 0x22);
                if (!c.length) break;
                g_phase = 1;
                good = in.bit;
            }
            const blocks::Code type = kKindI.entry[in.peek(2)];
            if (!type.length) break;
            in.bit += type.length;
            const bool field = dtd && in.get(1);
            const std::uint32_t qsc = type.level & 0x10 ? in.get(5) : g_qsc;
            std::int16_t dc[3];
            std::memcpy(dc, g_dc, sizeof dc);
            if (g_first) g_dc[0] = g_dc[1] = g_dc[2] = static_cast<std::int16_t>(128 << dc_precision());
            alignas(16) std::uint8_t yuv[384];
            const int by = Decoder::scale(qsc);
            bool fine = true;
            for (int b = 0; b < 6 && fine; ++b) {
                blocks::Direct to{g_block};
                fine = d.block(in, to, b < 4 ? 0 : b - 3, true, by);
                if (!fine) break;
                if (b < 4) blocks::show<false>(g_block, yuv + (b & 1) * 8 + (b >> 1) * (field ? 16 : 128), field ? 32 : 16);
                else blocks::show<false>(g_block, yuv + 256 + (b - 4) * 64, 8);
            }
            if (!fine) {
                std::memset(g_block.f, 0, sizeof g_block.f);
                std::memcpy(g_dc, dc, sizeof dc);
                break;
            }
            std::uint8_t *to = nullptr;
            const bool there = g_out.empty() && dmac::ipu_room(to) >= each / 16 && to >= g_ram && to + each <= g_ram + kRamSize;
            if (!there) {
                g_out.resize(g_out.size() + each);
                to = g_out.data() + g_out.size() - each;
            }
            if (rgb16) blocks::colour16(yuv, to, g_th0, g_th1);
            else blocks::colour32(yuv, to, 64, g_th0, g_th1);
            if (there) {
                dmac::ipu_wrote(each / 16);
                g_out_qwords += each / 16;
            }
            g_first = false;
            g_qsc = qsc;
            g_phase = 2;
            good = in.bit;
            over = false;
        }
        used(good);
    }
}

bool run_idec() {
    const bool dtd = (g_command >> 24) & 1u, rgb16 = (g_command >> 27) & 1u;
    for (;;) {
        bool ok = true;
        if (g_phase == 1 || g_phase == 2) run_idec_fast(dtd, rgb16);
        switch (g_phase) {
        case 0:
            ok = atomic([&] { skip(g_command & 0x3Fu); });
            if (ok) g_phase = 1;
            break;
        case 1:
            ok = atomic([&] {
                const std::uint32_t type = decode(tables().mb_i) & 0xFFFFu;
                const bool field = dtd && get(1);
                std::uint32_t qsc = g_qsc;
                if (type & 0x10u) qsc = get(5);
                std::int16_t raw[384];
                decode_macroblock(raw, true, field, g_first, qsc);
                std::uint8_t raw8[384];
                for (int i = 0; i < 384; ++i) raw8[i] = static_cast<std::uint8_t>(std::clamp<int>(raw[i], 0, 255));
                convert(raw8, rgb16);
                g_qsc = qsc;
            });
            if (ok) {
                g_first = false;
                g_phase = 2;
            }
            break;
        case 2:
            ok = atomic([&] {
                std::size_t avail;
                const std::uint32_t next = peek_soft(8, avail);
                if (avail < 8) throw NeedData{};
                if (next == 0) {
                    g_bit = (g_bit + 7) & ~std::size_t{7};
                    g_phase = 3;
                    return;
                }
                std::uint32_t v;
                do v = decode(tables().mbai) & 0xFFFFu;
                while (v == 0x22u || v == 0x23u);
                g_phase = 1;
            });
            break;
        case 3:
            ok = atomic([&] {
                for (;;) {
                    std::size_t avail;
                    const std::uint32_t code = peek_soft(24, avail);
                    if (avail < 24 || code == 1) {
                        g_phase = 4;
                        return;
                    }
                    if (code != 0) throw BadCode{};
                    g_bit += 8;
                }
            });
            break;
        default:
            g_ctrl |= kScd;
            return true;
        }
        if (!ok) return false;
        commit();
    }
}

bool run_command() {
    const std::uint32_t cmd = g_command;
    switch (cmd >> 28) {
    case kBclr:
        g_in.clear();
        g_bit = cmd & 0x7Fu;
        return true;
    case kIdec:
        return run_idec();
    case kBdec: {
        if (run_bdec_fast(cmd)) {
            if (start_code_follows()) {
                g_ctrl |= kScd;
                g_interrupt = false;
            }
            return true;
        }
        const bool ok = atomic([&] {
            skip(cmd & 0x3Fu);
            std::int16_t raw[384];
            decode_macroblock(raw, (cmd >> 27) & 1u, (cmd >> 25) & 1u, (cmd >> 26) & 1u, (cmd >> 16) & 0x1Fu);
            emit_raw16(raw);
        });
        if (!ok) return false;
        commit();
        if (start_code_follows()) {
            g_ctrl |= kScd;
            g_interrupt = false;
        }
        return true;
    }
    case kVdec: {
        const bool ok = atomic([&] {
            skip(cmd & 0x3Fu);
            const Lookup *table = nullptr;
            switch ((cmd >> 26) & 3u) {
            case 0: table = &tables().mbai; break;
            case 1:
                switch (picture_type()) {
                case 1: table = &tables().mb_i; break;
                case 2: table = &tables().mb_p; break;
                case 3: table = &tables().mb_b; break;
                default: throw BadCode{};
                }
                break;
            case 2: table = &tables().motion; break;
            default: table = &tables().dmv; break;
            }
            g_result = decode(*table);
        });
        if (ok) commit();
        return ok;
    }
    case kFdec: {
        const bool ok = atomic([&] {
            skip(cmd & 0x3Fu);
            g_result = peek(32);
        });
        if (ok) commit();
        return ok;
    }
    case kSetiq: {
        std::uint8_t *matrix = (cmd >> 27) & 1u ? g_nonintra_iq : g_intra_iq;
        std::uint8_t values[64];
        const bool ok = atomic([&] {
            skip(cmd & 0x3Fu);
            for (std::uint8_t &v : values) v = static_cast<std::uint8_t>(get(8));
        });
        if (!ok) return false;
        for (int k = 0; k < 64; ++k) matrix[kZigzag[k]] = values[k];
        commit();
        return true;
    }
    case kSetvq: {
        std::uint16_t values[16];
        const bool ok = atomic([&] {
            skip(cmd & 0x3Fu);
            for (std::uint16_t &v : values) v = static_cast<std::uint16_t>(get(16));
        });
        if (!ok) return false;
        std::memcpy(g_vqclut, values, sizeof values);
        commit();
        return true;
    }
    case kCsc:
        while (g_count) {
            bool later = false;
            std::uint32_t done = run_csc_film((cmd >> 27) & 1u, later);
            if (later) return false;
            if (!done) done = run_csc_fast((cmd >> 27) & 1u);
            if (done) {
                g_count -= done;
                continue;
            }
            std::uint8_t raw[384];
            const bool ok = atomic([&] {
                for (std::uint8_t &v : raw) v = static_cast<std::uint8_t>(get(8));
                convert(raw, (cmd >> 27) & 1u);
            });
            if (!ok) return false;
            commit();
            --g_count;
        }
        return true;
    case kSetth:
        g_th0 = static_cast<std::uint16_t>(cmd & 0x1FFu);
        g_th1 = static_cast<std::uint16_t>((cmd >> 16) & 0x1FFu);
        return true;
    default:
        std::fprintf(stderr, "[ipu] command 0x%08X is not implemented\n", cmd);
        return true;
    }
}

void drain() {
    std::uint8_t *to;
    while (g_out_pos + 32 <= g_out.size()) {
        const std::uint32_t n = std::min(dmac::ipu_room(to), static_cast<std::uint32_t>((g_out.size() - g_out_pos) / 16));
        if (!n || to < g_ram || to + static_cast<std::size_t>(n) * 16 > g_ram + kRamSize) break;
        std::memcpy(to, g_out.data() + g_out_pos, static_cast<std::size_t>(n) * 16);
        dmac::ipu_wrote(n);
        g_out_pos += static_cast<std::size_t>(n) * 16;
        g_out_qwords += n;
    }
    while (g_out_pos + 16 <= g_out.size() && dmac::ipu_push(g_out.data() + g_out_pos)) {
        g_out_pos += 16;
        ++g_out_qwords;
    }
    if (g_out_pos == g_out.size()) {
        g_out.clear();
        g_out_pos = 0;
    }
}

void step() {
    if (g_busy && g_decoding) {
        try {
            g_starved = !run_command();
            if (!g_starved) g_decoding = false;
        } catch (const BadCode &) {
            std::fprintf(stderr, "[ipu] bad code in command 0x%08X\n", g_command);
            g_ctrl |= kEcd;
            g_decoding = false;
            g_busy = false;
        }
    }
    drain();
    if (g_busy && !g_decoding && g_out.empty()) {
        g_busy = false;
        if (g_interrupt) hw::intc_raise(8);
    }
    top_up();
}

}

void reset() {
    g_in.clear();
    g_out.clear();
    g_bit = g_out_pos = 0;
    g_ctrl = g_result = g_command = 0;
    g_last = -1;
    g_busy = g_decoding = false;
    std::memcpy(g_intra_iq, kDefaultIntra, 64);
    std::fill(std::begin(g_nonintra_iq), std::end(g_nonintra_iq), 16);
    std::memset(g_vqclut, 0, sizeof g_vqclut);
    g_th0 = g_th1 = 0;
    std::memset(g_dc, 0, sizeof g_dc);
}

std::uint32_t read32(std::uint32_t a) {
    switch (a & 0xFFFFFFFCu) {
    case 0x10002000u:
        return g_last == kVdec || g_last == kFdec ? g_result : peek_now();
    case 0x10002004u:
        return g_busy ? 0x80000000u : 0u;
    case 0x10002010u: {
        const std::uint32_t ifc = g_starved ? 0u : static_cast<std::uint32_t>(std::min<std::size_t>(8, g_in.size() / 16));
        const std::uint32_t ofc = static_cast<std::uint32_t>(std::min<std::size_t>(8, (g_out.size() - g_out_pos) / 16));
        return (g_ctrl & ~0x800000FFu) | (g_busy ? 0x80000000u : 0u) | ifc | (ofc << 4);
    }
    case 0x10002020u: {
        if (g_starved) return 0;
        const std::uint32_t bp = static_cast<std::uint32_t>(g_bit & 127u);
        std::uint32_t ifc = static_cast<std::uint32_t>(g_in.size() / 16 - std::min(g_in.size() / 16, g_bit / 128));
        std::uint32_t fp = 0;
        if (bp && ifc) {
            fp = 1;
            --ifc;
        }
        return (fp << 16) | (std::min<std::uint32_t>(ifc, 8) << 8) | bp;
    }
    case 0x10002030u:
        return g_busy ? 0u : peek_now();
    case 0x10002034u:
        return g_busy || available() < 32 ? 0x80000000u : 0u;
    default:
        return 0;
    }
}

void write32(std::uint32_t a, std::uint32_t v) {
    switch (a) {
    case 0x10002000u: {
    }
        g_ctrl &= ~(kEcd | kScd);
        g_starved = false;
        ++g_commands[v >> 28];
        g_command = v;
        g_last = static_cast<int>(v >> 28);
        g_busy = g_decoding = g_interrupt = true;
        g_phase = 0;
        g_qsc = (v >> 16) & 0x1Fu;
        g_first = true;
        g_count = v & 0x7FFu;
        step();
        {
            static const char *trace = std::getenv("PS2_TRACE_IPU");
            static std::uint64_t traced = 0, from = trace ? std::strtoull(trace, nullptr, 10) : 0;
            if (trace && ++traced >= from && traced < from + 200000)
                std::fprintf(stderr, "[ipu] cmd 0x%08X -> result %08X ctrl %08X bit %zu next %08X%08X\n", v, g_result, g_ctrl, g_bit,
                             bits_at(g_bit, 32), bits_at(g_bit + 32, 32));
        }
        break;
    case 0x10002010u:
        if (v & kReset) {
            g_starved = false;
            g_in.clear();
            g_out.clear();
            g_bit = g_out_pos = 0;
            g_busy = g_decoding = false;
            g_th0 = g_th1 = 0;
        }
        g_ctrl = (g_ctrl & ~0x3FFF0000u) | (v & 0x3FFF0000u);
        break;
    default:
        if (a >= 0x10007010u && a < 0x10007020u) {
            const std::uint8_t *bytes = reinterpret_cast<const std::uint8_t *>(&v);
            g_in.insert(g_in.end(), bytes, bytes + 4);
            step();
        }
        break;
    }
}

void write_fifo(const std::uint8_t *qword) {
    g_in.insert(g_in.end(), qword, qword + 16);
    step();
}

void read_fifo(std::uint8_t *qword) {
    if (g_out_pos + 16 <= g_out.size()) {
        std::memcpy(qword, g_out.data() + g_out_pos, 16);
        g_out_pos += 16;
    } else {
        std::memset(qword, 0, 16);
    }
    step();
}

void dma_started(int) { step(); }

namespace {

struct Player {
    std::uint32_t place, step, kind, qsc;
    int moved[4];
    bool fresh;
};

bool read_motion(blocks::Bits &in, int *v, const unsigned *range) {
    for (int k = 0; k < 2; ++k) {
        const blocks::Code c = kMotion.entry[in.peek(11)];
        if (!c.length) return false;
        in.bit += c.length;
        const unsigned r = range[k];
        const int code = c.level, more = r && code ? static_cast<int>(in.get(r)) : 0, limit = 16 << r;
        int m = v[k];
        if (code > 0) {
            m += ((code - 1) << r) + more + 1;
            if (m >= limit) m -= 2 * limit;
        } else if (code < 0) {
            m -= ((-code - 1) << r) + more + 1;
            if (m < -limit) m += 2 * limit;
        }
        v[k] = m;
    }
    return true;
}

}

bool play_macroblocks(std::uint32_t sp, std::uint32_t total) {
    PS2_SPAN(g_main, kFilm);
#ifndef PS2_VITA
    static const bool off = std::getenv("PS2_NO_FILM") != nullptr, log = std::getenv("PS2_FILM_LOG") != nullptr;
    if (log && get32(sp + 96) < get32(kWidth)) {
        static std::uint32_t last = 0, pictures = 0;
        if (last && !get32(sp + 96)) {
            std::uint64_t h = 1469598103934665603ull;
            for (std::uint32_t k = 0; k < get32(kWidth) * get32(kHeight) * 384; ++k) h = (h ^ g_ram[(last & 0x1FFFFFFFu) + k]) * 1099511628211ull;
            std::fprintf(stderr, "[film] picture %u at %08X: %016llX\n", pictures++, last, static_cast<unsigned long long>(h));
        }
        last = get32(kCurrent);
    }
    if (off) return false;
#endif
    const std::uint32_t type = get32(kType), width = get32(kWidth), height = get32(kHeight);
    if (sp > kRamSize - 128 || type < 1 || type > 3 || !width || !height || width > 120 || height > 120) return false;
    const std::uint32_t size = width * height * 384;
    const film::Pictures pictures{get32(kCurrent) & 0x1FFFFFFFu, get32(kNewer) & 0x1FFFFFFFu, get32(kOlder) & 0x1FFFFFFFu, height, size};
    for (const std::uint32_t at : {pictures.current, pictures.newer, pictures.older})
        if ((at & 15u) || at > kRamSize - size) return false;
    Player now{get32(sp + 96), get32(sp + 100), get32(sp + 104), get32(kJob + 16), {}, get32(kJob + 36) != 0};
    const auto leave = [&] {
        film::hand_back(pictures, now.place, type);
        return false;
    };
    if (g_busy || !g_out.empty() || get32(kStructure) != 3 || !get32(kPlain)) return leave();

    g_ctrl = (g_ctrl & ~(0x3FFF0000u | kEcd | kScd)) | (type << 24) | (get32(kJob + 20) ? 0x100000u : 0u) | ((get32(kJob + 24) & 3u) << 16) | (get32(kJob + 28) ? 0x200000u : 0u) | (get32(kJob + 32) ? 0x400000u : 0u);
    const Decoder d;
    unsigned range[4];
    for (int k = 0; k < 4; ++k) {
        range[k] = get32(kRanges + static_cast<std::uint32_t>(k) * 4) - 1;
        if (type > 1 && range[k] > 8 && (k < 2 || type == 3)) return leave();
    }
    for (std::uint32_t k = 0; k < 4; ++k) now.moved[k] = static_cast<int>(get32(sp + 48 + k * 4));
    if (now.place >= total || total > width * height) return leave();

    film::begin(pictures, now.place, type);
    Run r;
    std::uint32_t good = static_cast<std::uint32_t>(g_bit), limit = 0;
    std::uint32_t column = now.place % width, row = now.place / width;
    bool all = false, any = false, over = false, last = false;
    Player was = now;
    std::int16_t dc[3];
    std::memcpy(dc, g_dc, sizeof dc);
    const auto undo = [&] {
        now = was;
        std::memcpy(g_dc, dc, sizeof dc);
    };
    for (;;) {
        if (now.place >= total) {
            all = true;
            break;
        }
        if (good + kMacroblockRoom * 8 > limit && !last) {
            if (limit) used(good);
            good = static_cast<std::uint32_t>(g_bit);
            r = {};
            last = !stretch(r, kMacroblockRoom);
            limit = r.bytes * 8;
        }
        if (good + 64 > limit) break;
        was = now;
        std::memcpy(dc, g_dc, sizeof dc);
        blocks::Bits in{r.at, good};
        if (!now.step) {
            if (!in.peek(23)) {
                over = true;
                break;
            }
            std::uint32_t v;
            while ((v = in.peek(11)) < 24) {
                if (v != 8 && v != 15) break;
                if (v == 8) now.step += 33;
                in.bit += 11;
            }
            const blocks::Code c = kAddress.entry[v];
            if (v < 24 || !c.length) { undo(); break; }
            in.bit += c.length;
            now.step += static_cast<std::uint32_t>(c.level);
        }
        std::uint32_t pattern = 0, flags = 0;
        bool own = false;
        if (now.step == 1) {
            const blocks::Code c = type == 1 ? kKindI.entry[in.peek(2)] : type == 2 ? kKindP.entry[in.peek(6)] : kKindB.entry[in.peek(6)];
            if (!c.length) { undo(); break; }
            in.bit += c.length;
            now.kind = static_cast<std::uint32_t>(c.level);
            own = now.kind & 1u;
            if (now.kind & 0x10u) now.qsc = in.get(5);
            if (((now.kind & 8u) && !read_motion(in, now.moved, range)) || ((now.kind & 4u) && !read_motion(in, now.moved + 2, range + 2))) { undo(); break; }
            pattern = own ? 63u : 0u;
            if ((now.kind & 3u) == 2u) {
                const blocks::Code p = kPattern.entry[in.peek(9)];
                if (!p.length) { undo(); break; }
                in.bit += p.length;
                pattern = static_cast<std::uint32_t>(p.level) & 63u;
            }
            if (own && now.fresh) g_dc[0] = g_dc[1] = g_dc[2] = static_cast<std::int16_t>(128 << dc_precision());
            if (type == 2 && !(now.kind & 9u)) now.moved[0] = now.moved[1] = 0;
        } else {
            now.kind &= ~1u;
            if (type == 2) now.moved[0] = now.moved[1] = 0;
        }
        std::uint32_t *const head = film::room(), *to = head + 1;
        if (own) {
            flags = film::kOwn;
        } else {
            const auto from = [&](const int *moved) {
                const int x = static_cast<int>(column * 32) + moved[0], y = static_cast<int>(row * 32) + moved[1];
                *to++ = (static_cast<std::uint32_t>(x) & 0xFFFFu) | static_cast<std::uint32_t>(y) << 16;
                return film::inside(pictures, x, y);
            };
            bool fits = true;
            if ((now.kind & 8u) || type == 2) fits = from(now.moved), flags |= film::kForward;
            if (fits && (now.kind & 4u)) fits = from(now.moved + 2), flags |= film::kBackward;
            if (!fits) { undo(); break; }
        }
        if (pattern) {
            const int by = Decoder::scale(now.qsc);
            bool fine = true;
            for (int b = 0; b < 6 && fine; ++b) {
                if (!(pattern & (32u >> b))) continue;
                blocks::Listed list{to};
                fine = d.block(in, list, b < 4 ? 0 : b - 3, own, by);
                to = list.to;
            }
            if (!fine) { undo(); break; }
        }
        if (last && in.bit > limit) { undo(); break; }
        *head = (column * height + row) | flags | pattern << 24;
        film::add(to);
        now.fresh = !own;
        if (own) std::fill(std::begin(now.moved), std::end(now.moved), 0);
        ++now.place;
        --now.step;
        if (++column == width) column = 0, ++row;
        good = in.bit;
        any = true;
    }
    film::end();
    if (limit) used(good);
    if (any) {
        for (std::uint32_t k = 0; k < 4; ++k) {
            put32(sp + 48 + k * 4, static_cast<std::uint32_t>(now.moved[k]));
            put32(sp + 64 + k * 4, static_cast<std::uint32_t>(now.moved[k]));
        }
        put32(sp + 0, 0), put32(sp + 4, 1), put32(sp + 8, 1), put32(sp + 12, 2), put32(sp + 16, 0), put32(sp + 20, 0);
        put32(sp + 96, now.place), put32(sp + 100, now.step), put32(sp + 104, now.kind), put32(sp + 108, 0);
        put32(kJob + 16, now.qsc), put32(kJob + 36, now.fresh);
        g_last = kBdec;
    }
#ifndef PS2_VITA
    if (log && !all && !over) std::fprintf(stderr, "[film] left to the game at macroblock %u of %u, type %u\n", now.place, total, type);
#endif
    return all || (!over && leave());
}

std::uint32_t still(const std::uint8_t *bits, std::uint32_t bytes, std::uint32_t columns, std::uint32_t rows, std::uint8_t *to, std::size_t stride) {
    const std::uint32_t how = bits[0];
    std::int16_t dc[3];
    for (std::int16_t &v : dc) v = static_cast<std::int16_t>(128 << (how & 3u));
    Decoder d(how & 0x10u, how & 0x20u, static_cast<int>(how & 3u), kDefaultIntra, kDefaultIntra);
    d.dc = dc;
    blocks::Block block{};
    blocks::Bits in{bits, 8};
    alignas(16) std::uint8_t yuv[384];
    std::uint32_t scale = 1;
    for (std::uint32_t n = 0; n < columns * rows; ++n) {
        if (n) {
            blocks::Code c;
            do {
                c = kAddress.entry[in.peek(11)];
                in.bit += c.length;
            } while (c.length && c.level >= 0x22);
            if (!c.length) return n;
        }
        const blocks::Code type = kKindI.entry[in.peek(2)];
        if (!type.length || in.bit > bytes * 8) return n;
        in.bit += type.length;
        const bool field = (how & 4u) && in.get(1);
        if (type.level & 0x10) scale = in.get(5);
        const int by = how & 0x40u ? kNonLinearScale[scale & 31u] : static_cast<int>(scale) * 2;
        for (int b = 0; b < 6; ++b) {
            blocks::Direct at{block};
            if (!d.block(in, at, b < 4 ? 0 : b - 3, true, by)) return n;
            if (b < 4) blocks::show<false>(block, yuv + (b & 1) * 8 + (b >> 1) * (field ? 16 : 128), field ? 32 : 16);
            else blocks::show<false>(block, yuv + 256 + (b - 4) * 64, 8);
        }
        blocks::colour32(yuv, to + n / columns * 16 * stride + n % columns * 64, stride, 0, 0);
    }
    return columns * rows;
}

void skip_filler() {
    while (!g_busy && g_out.empty() && !(g_bit & 7u)) {
        Run r;
        if (!stretch(r, 64)) return;
        const std::uint8_t *const b = r.at;
        const std::uint32_t from = static_cast<std::uint32_t>(g_bit / 8), n = r.bytes;
        std::uint32_t i = from;
        bool found = false;
        while (i + 3 <= n) {
            if (b[i + 2]) {
                if (b[i + 2] == 1 && !b[i] && !b[i + 1]) {
                    found = true;
                    break;
                }
                i += 3;
                continue;
            }
            for (++i; i + 10 <= n; i += 8) {
                std::uint64_t w;
                std::memcpy(&w, b + i + 2, 8);
                if (w) break;
            }
        }
        if (i == from) return;
        used(i * 8);
        if (found) return;
    }
}

void stats() {
    std::fprintf(stderr, "[ipu] commands:");
    for (int i = 0; i < 16; ++i)
        if (g_commands[i]) std::fprintf(stderr, " %X:%llu", i, static_cast<unsigned long long>(g_commands[i]));
    std::fprintf(stderr, " stalls %llu out %llu qwords, busy %d decoding %d cmd 0x%08X in %zu bytes bit %zu out %zu\n",
                 static_cast<unsigned long long>(g_stalls), static_cast<unsigned long long>(g_out_qwords), g_busy, g_decoding, g_command,
                 g_in.size(), g_bit, g_out.size() - g_out_pos);
}

}

namespace ps2::ipu {

void state(ps2::state::Stream &s) {
    s.tag("ipu");
    s.vec(g_in);
    s.size(g_bit);
    s.vec(g_out);
    s.size(g_out_pos);
    s.pod(g_ctrl);
    s.pod(g_result);
    s.pod(g_command);
    s.pod(g_last);
    s.pod(g_busy);
    s.pod(g_decoding);
    s.pod(g_interrupt);
    s.pod(g_starved);
    s.pod(g_phase);
    s.pod(g_qsc);
    s.pod(g_count);
    s.pod(g_first);
    s.pod(g_intra_iq);
    s.pod(g_nonintra_iq);
    s.pod(g_vqclut);
    s.pod(g_th0);
    s.pod(g_th1);
    s.pod(g_dc);
}

}
