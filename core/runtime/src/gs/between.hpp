#pragma once

#include "fast.hpp"

#include <cstdint>
#include <vector>

namespace ps2::gs::between {

constexpr int kCars = 8;
struct Moment {
    std::uint64_t frame = 0;
    float eye[4][4];
    float narrow;
    std::uint32_t cars;
    struct Place { float at[3], turn[3]; };
    struct Car {
        std::uint32_t which;
        Place here;
    } car[kCars];
};
void moment(const Moment &m);
void decided(std::uint64_t frame, bool picture);
bool has_own(std::uint64_t frame);
bool left_out(std::uint64_t frame);

struct Counts {
    std::uint32_t pictures = 0, no_eye = 0, no_next = 0, jumped = 0, spoilt = 0, elsewhere = 0;
    std::uint32_t views = 0, moving = 0, strips = 0;
    std::uint32_t cars = 0, lost = 0;
};

class Motion {
public:
    bool prepare(const fast::View *const *views, std::size_t count, std::uint32_t number, unsigned later);
    void move(fast::View &v);
    bool move(const fast::Draw &d, const fast::GpuVertex *from, fast::GpuVertex *to, std::uint32_t count);
    std::uint64_t frame() const { return now_.frame; }

private:
    struct Way {
        float m[3][4];
    };
    struct Row { float v[4]; };
    void apply(const Way &w, fast::View &v, bool far) const;
    Moment now_{}, then_{};
    Way world_{}, cars_[kCars]{};
    float at_[kCars][3] = {};
    std::uint32_t count_ = 0;
    float wide_ = 1, high_ = 1, wide_then_ = 1, high_then_ = 1;
    float far_ = 0, near_ = 0;
    float scale_[4] = {}, base_[4] = {};
};
Counts take_counts();
void not_possible(bool spoilt);

bool shows_world(const fast::View &v);

}
