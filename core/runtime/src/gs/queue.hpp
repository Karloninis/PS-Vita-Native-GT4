#pragma once

#include "ps2/system.hpp"

#include <atomic>
#if !defined(__EMSCRIPTEN__) && !defined(__linux__) && !defined(PS2_VITA)
#include <condition_variable>
#include <mutex>
#endif
#include <cstddef>
#include <cstdint>
#include <memory>

namespace ps2::gs::queue {

enum Type : std::uint32_t { kWrap, kGif, kGifReset, kReset, kSoftReset, kVblank, kPresent, kDownload, kVif1, kVif1Write, kVuReset, kState, kVuFence, kDownloadAsync, kPath3Idle, kVif1Chain, kGpuRun, kGifRef, kPictureWanted, kStrip, kView, kSecure, kLookAgain, kSoundData, kSendPicture, kKnown };

enum class Role { Emulation, Vu, Render, Film, Disc, Sound, Aside, Beside, Side, count };
extern std::atomic<bool> g_at_work[static_cast<int>(Role::count)];
extern void (*g_woken)(Role role);

struct Header {
    std::uint32_t type, bytes, arg0, arg1;
};

class Ring {
public:
    void start(std::size_t capacity);
    bool active() const { return capacity_ != 0; }
    void post(Type type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes);
    void append(Type type, const void *data, std::uint32_t bytes, std::uint32_t most);
    void *last(Type type, std::uint32_t bytes) { return open_ && open_type_ == type && open_bytes_ >= bytes ? place(open_at_) + sizeof(Header) + open_bytes_ - bytes : nullptr; }
    const Header *next() {
        for (;;) {
            if (read_ == head_seen_ && read_ == (head_seen_ = head_.load(std::memory_order_acquire))) {
                if (unsaid_) say_freed();
                return nullptr;
            }
            const auto *const h = reinterpret_cast<const Header *>(place(read_));
            if (h->type != kWrap) return h;
            const std::uint32_t rest = capacity_ - (read_ & (capacity_ - 1));
            read_ += rest, unsaid_ += rest;
        }
    }
    void pop(std::uint32_t payload) {
        const std::uint32_t bytes = sizeof(Header) + ((payload + 15u) & ~15u);
        read_ += bytes;
        if ((unsaid_ += bytes) > capacity_ / 16) say_freed();
    }
    bool peek(Header &header, const std::uint8_t *&payload) {
        const Header *const h = next();
        if (!h) return false;
        header = *h;
        payload = reinterpret_cast<const std::uint8_t *>(h + 1);
        return true;
    }
    void pop(const Header &header) { pop(header.bytes); }
    bool empty() const { return head_.load() == tail_.load(); }
    std::uint32_t position() const { return head_.load(); }
    void wait_for_work(int timeout_ms);
    void wake();
    void patient(std::uint32_t posts) { patience_ = posts; }
    void announce() {
        if (open_) close();
        if (held_) held_ = 0, rouse();
    }

private:
    void rouse();
    std::uint32_t reserve(std::uint32_t need);
    std::uint8_t *place(std::uint32_t position) const { return buffer_ + (position & (capacity_ - 1)); }
    void close();
    void say_freed();
    std::uint32_t open_at_ = 0;
    bool open_ = false;
    Type open_type_ = kWrap;
    std::uint32_t open_bytes_ = 0, open_most_ = 0;
    std::uint32_t patience_ = 0, held_ = 0, tail_seen_ = 0;
    std::unique_ptr<std::uint8_t[]> memory_;
    std::uint8_t *buffer_ = nullptr;
    std::uint32_t capacity_ = 0;
    alignas(64) std::atomic<std::uint32_t> head_{0};
    alignas(64) std::atomic<std::uint32_t> tail_{0};
    std::uint32_t head_seen_ = 0, read_ = 0, unsaid_ = 0;
    alignas(64) std::atomic<std::uint32_t> posted_{0};
    alignas(64) std::atomic<std::uint32_t> freed_{0};
    std::atomic<std::uint32_t> consumer_waiting_{0}, producer_waiting_{0};
#if !defined(__EMSCRIPTEN__) && !defined(__linux__) && !defined(PS2_VITA)
    std::mutex wake_mutex_;
    std::condition_variable wake_cv_;
#endif
};

Ring &render();
Ring &vu();
#ifdef PS2_VITA
inline std::uint32_t this_thread() {
    std::uint32_t v;
    __asm__("mrc p15, 0, %0, c13, c0, 3" : "=r"(v));
    return v;
}
extern std::uint32_t g_vu_thread, g_render_thread, g_film_thread, g_disc_thread, g_sound_thread, g_aside_thread, g_beside_thread, g_side_thread;
struct RoleHere {
    operator Role() const {
        const std::uint32_t here = this_thread();
        return here == g_vu_thread ? Role::Vu : here == g_render_thread ? Role::Render : here == g_film_thread ? Role::Film : here == g_disc_thread ? Role::Disc : here == g_sound_thread ? Role::Sound : here == g_aside_thread ? Role::Aside : here == g_beside_thread ? Role::Beside : here == g_side_thread ? Role::Side : Role::Emulation;
    }
    void operator=(Role r) const {
        if (r == Role::Vu) g_vu_thread = this_thread();
        if (r == Role::Render) g_render_thread = this_thread();
        if (r == Role::Film) g_film_thread = this_thread();
        if (r == Role::Disc) g_disc_thread = this_thread();
        if (r == Role::Sound) g_sound_thread = this_thread();
        if (r == Role::Aside) g_aside_thread = this_thread();
        if (r == Role::Beside) g_beside_thread = this_thread();
        if (r == Role::Side) g_side_thread = this_thread();
    }
};
inline RoleHere role() { return {}; }
#else
Role &role();
#endif
Ring &outbox();

bool active();
bool vu_active();
void post(Type type, std::uint32_t arg0, std::uint32_t arg1, const void *data, std::uint32_t bytes);

void wait(std::atomic<std::uint32_t> &value, std::uint32_t seen, int timeout_ms = -1);
double waited_ms(Role role);
void add_waited(Role role, std::uint64_t us);
extern std::atomic<std::uint64_t> g_why_us[static_cast<int>(Why::count)];
extern std::atomic<std::uint32_t> g_why_times[static_cast<int>(Why::count)];
void wait_for(Why why, std::atomic<std::uint32_t> &value, std::uint32_t seen);
void notify(std::atomic<std::uint32_t> &value);

}
