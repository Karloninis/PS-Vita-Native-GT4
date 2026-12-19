#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace stretch {

class Player {
public:
    static constexpr std::uint32_t kFade = 256;
    static constexpr std::uint32_t kLeast = 240, kMost = 960;
    static constexpr std::uint32_t kKept = kMost + 64;
    static constexpr std::uint32_t kStart = 2400;
    static constexpr std::uint32_t kLow = 1100, kHigh = 4000;

    struct Counts {
        std::uint32_t repeated = 0, left_out = 0, silent = 0;
    };

    void play(const std::int16_t *ring, std::uint32_t size, std::uint32_t &at, std::uint32_t written, std::int16_t *to, std::uint32_t count) {
        ring_ = ring;
        mask_ = size - 1;
        std::uint32_t there = written - at;
        if (written != seen_) seen_ = written, alone_ = 0;
        if (!playing_ && there >= std::max(kStart, count)) playing_ = fresh_ = true, alone_ = 0, turns_ = 0;
        if (!playing_) {
            std::memset(to, 0, count * 4);
            counts.silent += count;
            return;
        }
        ++turns_;
        std::int32_t jump = 0;
        if (there < kLow + count && there >= kFade) {
            if (++alone_ > 7) return stop(at, there, to, count);
            const std::uint32_t least = there + kLeast < count ? count - there : there < count ? 480 : kLeast;
            if (least + 64 < kMost) jump = -static_cast<std::int32_t>(piece(at, least, kMost, -1));
            counts.repeated += static_cast<std::uint32_t>(-jump);
        } else if (there > kHigh && turns_ >= 6) {
            jump = static_cast<std::int32_t>(piece(at, kLeast, kMost, 1));
            counts.left_out += static_cast<std::uint32_t>(jump);
        }
        if (jump) turns_ = 0;
        if (static_cast<std::int32_t>(there) - jump < static_cast<std::int32_t>(count)) return stop(at, there, to, count);
        std::uint32_t i = 0;
        if (jump) {
            for (; i < kFade; ++i)
                for (int c = 0; c < 2; ++c) {
                    const std::int32_t a = sample(at + i, c), b = sample(at + static_cast<std::uint32_t>(jump) + i, c);
                    to[i * 2 + c] = static_cast<std::int16_t>(a + (b - a) * static_cast<std::int32_t>(i) / static_cast<std::int32_t>(kFade));
                }
            at += static_cast<std::uint32_t>(jump);
        }
        copy(to + i * 2, at + i, count - i);
        at += count;
        if (fresh_) ramp(to, 0, 1), fresh_ = false;
    }

    Counts counts;

private:
    std::int32_t sample(std::uint32_t n, int channel) const { return ring_[(n & mask_) * 2 + static_cast<std::uint32_t>(channel)]; }

    void copy(std::int16_t *to, std::uint32_t from, std::uint32_t count) const {
        while (count) {
            const std::uint32_t start = from & mask_, n = std::min(count, mask_ + 1 - start);
            std::memcpy(to, ring_ + start * 2, n * 4);
            to += n * 2;
            from += n;
            count -= n;
        }
    }

    static void ramp(std::int16_t *to, int first, int last) {
        for (std::uint32_t i = 0; i < kFade; ++i) {
            const std::int32_t g = last > first ? static_cast<std::int32_t>(i) : static_cast<std::int32_t>(kFade - i);
            to[i * 2] = static_cast<std::int16_t>(to[i * 2] * g / static_cast<std::int32_t>(kFade));
            to[i * 2 + 1] = static_cast<std::int16_t>(to[i * 2 + 1] * g / static_cast<std::int32_t>(kFade));
        }
    }

    void stop(std::uint32_t &at, std::uint32_t there, std::int16_t *to, std::uint32_t count) {
        std::memset(to, 0, count * 4);
        const std::uint32_t n = std::min({there, count, kFade});
        copy(to, at, n);
        ramp(to, 1, 0);
        at += n;
        counts.silent += count - n;
        playing_ = false;
    }

    std::uint32_t piece(std::uint32_t at, std::uint32_t least, std::uint32_t most, int direction) {
        constexpr std::uint32_t kBy = 4, kPoints = kFade / kBy;
        float like[kPoints], other[kMost / kBy + kPoints + 2];
        const std::uint32_t steps = (most - least) / kBy;
        for (std::uint32_t n = 0; n < kPoints; ++n) like[n] = rough(at + n * kBy);
        const std::uint32_t lowest = direction < 0 ? at - least - steps * kBy : at + least;
        for (std::uint32_t n = 0; n < steps + kPoints; ++n) other[n] = rough(lowest + n * kBy);
        float energy = 1.0f;
        for (std::uint32_t n = 0; n < kPoints; ++n) energy += other[n] * other[n];
        float best = -1e30f;
        std::uint32_t found = 0;
        for (std::uint32_t k = 0; k <= steps; ++k) {
            if (k) energy += other[k + kPoints - 1] * other[k + kPoints - 1] - other[k - 1] * other[k - 1];
            const float score = rated(dot(like, other + k, kPoints), energy);
            if (score > best) best = score, found = k;
            if (k + kPoints >= steps + kPoints) break;
        }
        const std::uint32_t near = lowest + found * kBy;
        float fine[kFade], there[kFade + 2 * kBy];
        for (std::uint32_t n = 0; n < kFade; ++n) fine[n] = both(at + n);
        for (std::uint32_t n = 0; n < kFade + 2 * kBy; ++n) there[n] = both(near - kBy + n);
        energy = 1.0f;
        for (std::uint32_t n = 0; n < kFade; ++n) energy += there[n] * there[n];
        best = -1e30f;
        std::uint32_t place = near;
        for (std::uint32_t k = 0; k < 2 * kBy; ++k) {
            if (k) energy += there[k + kFade - 1] * there[k + kFade - 1] - there[k - 1] * there[k - 1];
            const float score = rated(dot(fine, there + k, kFade), energy);
            if (score > best) best = score, place = near - kBy + k;
        }
        const std::uint32_t length = direction < 0 ? at - place : place - at;
        return std::clamp(length, least, most);
    }

    static float rated(float product, float energy) { return product < 0 ? -product * product / energy : product * product / energy; }
    static float dot(const float *a, const float *b, std::uint32_t n) {
        float s0 = 0, s1 = 0, s2 = 0, s3 = 0;
        for (std::uint32_t i = 0; i < n; i += 4) {
            s0 += a[i] * b[i];
            s1 += a[i + 1] * b[i + 1];
            s2 += a[i + 2] * b[i + 2];
            s3 += a[i + 3] * b[i + 3];
        }
        return s0 + s1 + s2 + s3;
    }
    float both(std::uint32_t n) const { return static_cast<float>(sample(n, 0) + sample(n, 1)); }
    float rough(std::uint32_t n) const {
        std::int32_t s = 0;
        for (std::uint32_t k = 0; k < 4; ++k) s += sample(n + k, 0) + sample(n + k, 1);
        return static_cast<float>(s);
    }

    const std::int16_t *ring_ = nullptr;
    std::uint32_t mask_ = 0, seen_ = 0, alone_ = 0, turns_ = 0;
    bool playing_ = false, fresh_ = false;
};

}
