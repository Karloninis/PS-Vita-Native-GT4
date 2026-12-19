#pragma once

#include <atomic>
#include <cstdint>

#ifdef PS2_VITA
#include <psp2/kernel/processmgr.h>
#endif

namespace ps2::spans {

enum Kind : std::uint8_t {
    kOther, kWaiting,
    kUnpack, kProgram, kHandOver,
    kPacket, kPrepare, kTexture, kUpload, kPalette, kGeneral, kDraw, kSceneBegin, kSceneEnd, kGpu, kShow,
    kSource, kTarget, kRefresh, kCarryOut, kGif, kPresent, kReadBack,
    kSound, kInputOutput, kList, kDisc, kFilm,
    kMacroblock, kColour,
    kResting, kKeeping,
    kKinds
};

struct Track {
    bool on = false;
    Kind now = kOther;
    std::uint64_t since = 0;
    std::uint64_t us[kKinds] = {};
    std::uint32_t times[kKinds] = {};
    std::uint32_t pictures = 0, measured = 0;
};

#ifdef PS2_VITA
inline Track g_vector, g_drawing, g_hands, g_main, g_film, g_sound, g_disc, g_aside, g_beside, g_side;

inline std::uint64_t clock_us() { return sceKernelGetProcessTimeWide(); }

inline Kind turn(Track &t, Kind to) {
    const std::uint64_t now = clock_us();
    const Kind before = t.now;
    t.us[before] += now - t.since;
    t.since = now;
    t.now = to;
    return before;
}

class Span {
public:
    Span(Track &t, Kind k, bool wanted = true) : t_(t), on_(t.on && wanted) {
        if (!on_) return;
        ++t.times[k];
        before_ = turn(t, k);
    }
    ~Span() {
        if (on_ && t_.on) turn(t_, before_);
    }
    Span(const Span &) = delete;
    Span &operator=(const Span &) = delete;

private:
    Track &t_;
    bool on_;
    Kind before_ = kOther;
};

struct Program {
    std::uint32_t address = 0, runs = 0;
    std::uint64_t us = 0;
};
inline Program g_programs[64];

inline void tally(std::uint32_t address, std::uint64_t us) {
    for (std::uint32_t k = address >> 3, tries = 0; tries < 64; ++k, ++tries) {
        Program &p = g_programs[k & 63u];
        if (p.runs && p.address != address) continue;
        p.address = address;
        ++p.runs;
        p.us += us;
        return;
    }
}

inline std::atomic<bool> g_wanted{false};
inline void next(Track &t, std::uint32_t one_in) {
    if (t.on) {
        turn(t, kOther);
        ++t.measured;
        t.on = false;
    }
    if (++t.pictures % one_in == 0 && g_wanted.load(std::memory_order_relaxed)) {
        t.since = clock_us();
        t.now = kOther;
        t.on = true;
    }
}

#define PS2_SPAN_NAME2(line) ps2_span_##line
#define PS2_SPAN_NAME(line) PS2_SPAN_NAME2(line)
#define PS2_SPAN(track, kind) const ps2::spans::Span PS2_SPAN_NAME(__LINE__)(ps2::spans::track, ps2::spans::kind)
#define PS2_SPAN_OF(track, kind) const ps2::spans::Span PS2_SPAN_NAME(__LINE__)(track, ps2::spans::kind)
#define PS2_SPAN_IF(wanted, track, kind) const ps2::spans::Span PS2_SPAN_NAME(__LINE__)(ps2::spans::track, ps2::spans::kind, wanted)
#define PS2_SPAN_NEXT(track, one_in) ps2::spans::next(ps2::spans::track, one_in)
#else
#define PS2_SPAN(track, kind) ((void)0)
#define PS2_SPAN_OF(track, kind) ((void)0)
#define PS2_SPAN_IF(wanted, track, kind) ((void)0)
#define PS2_SPAN_NEXT(track, one_in) ((void)0)
#endif

}
