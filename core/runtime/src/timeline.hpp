#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace ps2::timeline {

enum Lane : std::uint8_t { kGame, kPicture, kCars, kVector, kDrawing, kHands, kGpu, kSound, kSecond, kLanes };
enum What : std::uint8_t {
    kWaits, kWorks,
    kBlank, kAwake,
    kLogicDone, kThere, kSent, kEnds, kEnded, kCarried, kAway, kNone,
    kGroup, kGroupDone, kSounds, kJoin, kJoined,
    kBegins, kDrawn, kDone, kHelps, kHelped,
    kPresent, kWhats
};

extern std::atomic<bool> g_on;
void add(Lane lane, What what);
inline void mark(Lane lane, What what) {
    if (g_on.load(std::memory_order_relaxed)) [[unlikely]] add(lane, what);
}
void blank();

bool record(unsigned blanks);
bool ready();
void read(const std::function<void(const std::string &)> &line);
extern int (*g_core)();

}
