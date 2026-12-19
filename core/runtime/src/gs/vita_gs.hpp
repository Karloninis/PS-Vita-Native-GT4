#pragma once

#include "gpu_vu.hpp"
#include "gs.hpp"

#include <cstdint>
#include <vector>

namespace ps2::gs::vita {

struct Point {
    float x, y, z;
    std::uint32_t color;
};

struct Batch {
    std::uint32_t first_point, first_index, indices;
    bool depth_always;
    const gpu_vu::Shape *shape = nullptr;
    std::uint32_t chunk = 0, constants = 0;
    float window[2][4] = {};
};

struct Frame {
    Point *points = nullptr;
    std::uint16_t *indices = nullptr;
    std::uint32_t point_room = 0, index_room = 0;
    std::uint32_t point_count = 0, index_count = 0;
    std::vector<Batch> batches;
    std::vector<float> constants;
    std::uint32_t buffer = 0;
    bool overflow = false;

    void clear() {
        point_count = index_count = 0;
        batches.clear();
        constants.clear();
        overflow = false;
    }
    bool empty() const { return batches.empty(); }
};

using NextFrame = Frame *(*)(Frame *done);

void start(NextFrame next, float width, float height);
bool started();

void draw(const State &s, const Vertex *queue, int count);

void add_run(const gpu_vu::Run &run, const float *constants);

std::uint32_t packet(const std::uint8_t *data, std::uint32_t qwc);

}
