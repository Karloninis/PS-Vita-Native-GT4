#pragma once

#include "gs.hpp"

#include "../copy.hpp"
#include "ps2/film.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace ps2::gs::fast {

struct GpuVertex {
    std::uint16_t x, y;
    float z;
    std::uint8_t r, g, b, a;
    float s, t, q;
    std::uint8_t fog, unused[3];
};
static_assert(sizeof(GpuVertex) == 28);

enum class Form : std::uint8_t { Small, Large, Normal, Pair };
inline constexpr std::uint32_t kFormBytes[4] = {16, 24, 32, 48};

enum class Look : std::uint8_t { Paint, Lamps, Mirror, Gleam, Around, Morph };
inline constexpr std::uint32_t kLooks = 6, kLights[kLooks] = {3, 16, 6, 5, 6, 4};
inline constexpr bool reflects(Look l) { return l == Look::Mirror || l == Look::Around; }

struct View {
    float matrix[4][4];
    float scale[4], base[4];
    float limit;
    float one, texel;
    float power[3];
    Look look;
    Form form;
    std::uint8_t turn;
    float light[16][4];
    std::size_t bytes() const { return offsetof(View, light) + kLights[static_cast<int>(look)] * 16u; }
};

using Handle = std::uint32_t;

enum class Format : std::uint8_t { Rgba8, Index8, Index4 };

union PixelKey {
    struct {
        std::uint32_t texture : 1;
        std::uint32_t function : 2;
        std::uint32_t texture_alpha : 1;
        std::uint32_t clamp : 1;
        std::uint32_t fog : 1;
        std::uint32_t alpha_test : 2;
        std::uint32_t blend : 1;
        std::uint32_t a : 2, b : 2, c : 2, d : 2;
        std::uint32_t date : 2;
        std::uint32_t write_rgb : 1, write_a : 1;
        std::uint32_t set_alpha : 1;
        std::uint32_t scissor : 1;
        std::uint32_t opaque_target : 1;
        std::uint32_t tone : 1;
        std::uint32_t lines : 2;
        std::uint32_t alpha_bits : 1;
        std::uint32_t straight : 1;
        std::uint32_t own : 1;
        std::uint32_t unit : 1;
        std::uint32_t special : 1;
    };
    std::uint32_t bits = 0;
    bool reads_target() const { return (blend && !unit) || date || (tone && !special) || alpha_bits || own; }
    bool shine() const { return special && function == 2; }
    bool curve() const { return special && tone && !function; }
    bool strong() const { return blend && unit && c == 3; }
    unsigned places() const { return special && function == 3 ? a + 4u * b : 0; }
};
static_assert(sizeof(PixelKey) == 4);

inline constexpr float kCurve[4] = {1.72582f, -2.26748f, 2.7222f, -1.1882f};

enum class Depth : std::uint8_t { Never, Always, GreaterEqual, Greater };

struct Each {
    const View *view;
    std::uint32_t view_serial;
    std::uint32_t first_vertex, first_index, indices;
    float offset[3];
    std::uint16_t across;
    bool stream;
    bool covers;
    bool before;
    std::uint8_t alpha_least, alpha_most;
    Each() : view(nullptr), view_serial(0), first_vertex(0), first_index(0), indices(0), offset{}, across(0), stream(false), covers(false), before(false), alpha_least(0), alpha_most(255) {}
    struct Nothing {};
    explicit Each(Nothing) {}
};

struct alignas(32) Draw : Each {
    PixelKey pixel;
    Depth depth;
    bool depth_write;
    bool linear;
    bool from_target;
    Handle texture;
    Handle other;
    const float (*places)[4];
    const std::uint32_t *palette;
    float scale[3];
    float texture_scale[2], texture_offset[2];
    float clamp[4];
    float alpha_low, alpha_high;
    float fix;
    float bits[2];
    float fog[3];
    std::uint16_t scissor[4];
    std::uint8_t texture_least, texture_most;
    bool edge[2];

    Draw() : depth(Depth::Always), depth_write(false), linear(false), from_target(false), texture(0), other(0), places(nullptr), palette(nullptr), scale{}, texture_scale{}, texture_offset{}, clamp{}, alpha_low(0), alpha_high(0), fix(0), bits{1, 256}, fog{}, scissor{}, texture_least(0), texture_most(255), edge{} {}
    Draw(const Draw &o) : Each(Nothing{}) { copy_lines<sizeof(Draw)>(static_cast<void *>(this), &o); }
    Draw(const Draw &o, const Each &e) : Each(Nothing{}) {
        copy_lines<sizeof(Draw)>(static_cast<void *>(this), &o);
        static_cast<Each &>(*this) = e;
    }
    Draw &operator=(const Draw &o) {
        copy_lines<sizeof(Draw)>(static_cast<void *>(this), &o);
        return *this;
    }
};

struct Stream {
    GpuVertex *vertices = nullptr;
    std::uint16_t *indices = nullptr;
    std::uint32_t vertex_room = 0, index_room = 0;
};

struct Models {
    std::uint8_t *memory = nullptr;
    std::uint32_t bytes = 0;
    std::uint32_t looks = (1u << kLooks) - 1;
    bool cuts = false;
};

class Backend {
public:
    virtual ~Backend() = default;

    virtual GpuVertex *vertices(std::uint32_t count, std::uint32_t &first) = 0;
    virtual std::uint16_t *indices(std::uint32_t count, std::uint32_t &first) = 0;
    virtual Stream stream() { return {}; }
    virtual Models models() { return {}; }

    virtual Handle texture(Format format, std::uint32_t width, std::uint32_t height, const void *pixels, std::uint32_t stride, bool far = false) = 0;
    virtual ipu::film::Room film_room() { return {}; }
    virtual Handle film(const std::uint8_t *, std::uint32_t, std::uint32_t, std::uint32_t) { return 0; }
    virtual std::uint32_t *palette(std::uint32_t colors, const std::uint32_t *rgba) = 0;
    virtual void free_texture(Handle h, bool idle) = 0;
    virtual void free_palette(std::uint32_t *p, std::uint32_t colors) = 0;

    virtual Handle target(std::uint32_t width, std::uint32_t height, bool depth, std::uint32_t lines) = 0;
    virtual void free_target(Handle h) = 0;
    virtual Handle renew(Handle) { return 0; }
    enum How : unsigned { kNew = 1, kLast = 2, kOwn = 4 };
    virtual void bind(Handle color, Handle depth, unsigned how = 0) = 0;
    virtual void as_before(Handle, unsigned) {}
    virtual void unwanted(Handle) {}
    virtual void anew(Handle) {}
    virtual void like(Handle, Handle) {}
    static constexpr std::uint32_t kRooms = 6, kRoomWidth = 256, kRoomRows = 2048;
    static constexpr std::uint32_t kTogether[] = {32, 64, 128, 256, 384, 512, 768, 1024, 1280, 1536, 2048};
    virtual Handle part(std::uint32_t room, std::uint32_t row, std::uint32_t width, std::uint32_t height) = 0;
    virtual void together(std::uint32_t room, std::uint32_t row, std::uint32_t rows, bool deep) = 0;
    virtual void draw(const Draw &d) = 0;
    virtual void draw(const Draw &d, const Each &e) { draw(Draw(d, e)); }
    virtual void draw_all(const Draw *d, std::uint32_t count) {
        for (; count; --count, ++d)
            if (d->indices) draw(*d);
    }
    virtual bool told(std::uint32_t) { return true; }
    virtual void write(Handle target, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height, const std::uint32_t *rgba) = 0;
    virtual void read(Handle target, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height, std::uint32_t *rgba, bool wait = true) = 0;
    virtual void tone(const std::uint32_t *rgb) = 0;
    virtual void present(Handle target, float x, float y, float width, float height) = 0;
    virtual std::uint32_t next_frame() = 0;
    virtual std::uint32_t finished() = 0;

    virtual void keep(bool) {}
    virtual bool once_more(std::uint32_t  , unsigned  ) { return false; }
};

struct Stats {
    std::uint32_t draws = 0, batches = 0, vertices = 0, indices = 0, binds = 0, textures_made = 0, palettes_made = 0, uploads = 0, uploads_done = 0, tone_passes = 0, skipped = 0, rested = 0, moved = 0;
    std::uint32_t trades = 0;
    std::uint32_t half_drawn = 0;
    std::uint32_t stored = 0, refreshed = 0, refreshes = 0, targets = 0, read_back = 0;
};

void start(Backend *backend);
bool on();
Backend *backend();
void reset();
Stats take_stats();
void draw_lines(std::uint32_t eighths);
void keep_pictures(bool yes);
bool once_more(unsigned later, bool in_any_case = false);
void known(std::uint32_t number, std::uint32_t frame);
void rest_small(std::uint32_t level);
extern std::atomic<std::uint32_t> g_lamps_asked;

void draw(const State &s, const Vertex *queue, int count);
std::uint32_t packet(const std::uint8_t *data, std::uint32_t qwc);
void strips(const void *payload, std::uint32_t bytes);
void view(const void *view);
void poll();
void image_begin(const State &s);
void image_data(const std::uint8_t *data, std::size_t bytes);
void look_again();
void secure(const std::uint8_t *data, std::size_t bytes);
void load_clut(const State &s, std::uint64_t tex0);
void local_copy(const State &s);
void download(const State &s);
void download_later(const State &s, void (*take)(const std::uint8_t *, std::size_t));
bool present(DisplayRegs &r, bool drawn = true, bool latest = false);
void images_came(std::uint32_t sent);

}
