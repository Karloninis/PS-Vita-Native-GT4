#include "planner.hpp"

#include "between.hpp"

#include "ps2/system.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ps2::gs::fast {

std::atomic<std::uint32_t> g_lamps_asked{0};

namespace {

Planned g_planned;

struct List {
    Handle color = 0, depth = 0;
    bool tone = false;
    std::vector<Draw> draws;
    std::vector<Handle> from;
};

struct Range { int least, most; };
Range alpha_of(const Draw &d) {
    const PixelKey k = d.pixel;
    const int vl = d.alpha_least, vm = d.alpha_most, tl = d.texture_least, tm = d.texture_most;
    if (k.own) return {0, 255};
    if (!k.texture || !k.texture_alpha) return {vl, vm};
    switch (k.function) {
    case 0: return {tl * vl >> 7, std::min(255, tm * vm >> 7)};
    case 2: return {std::min(255, tl + vl), std::min(255, tm + vm)};
    default: return {tl, tm};
    }
}

bool simplify_test(Draw &d) {
    if (!d.pixel.alpha_test) return true;
    const Range a = alpha_of(d);
    const int low = static_cast<int>(d.alpha_low * 255.0f + 1.0f), high = static_cast<int>(d.alpha_high * 255.0f);
    const bool inside = a.least >= low && a.most <= high, outside = a.most < low || a.least > high;
    if (d.pixel.alpha_test == 1 ? outside : inside) return false;
    if (d.pixel.alpha_test == 1 ? inside : outside) {
        d.pixel.alpha_test = 0;
        ++g_planned.untested;
    }
    return true;
}

void simplify_blending(Draw &d) {
    PixelKey &k = d.pixel;
    if (!k.blend || k.c == 1 || k.strong()) return;
    float factor = d.fix;
    if (k.c == 0) {
        const Range a = alpha_of(d);
        if (a.least != a.most || (a.most && a.most != 128)) return;
        factor = a.most ? 1.0f : 0.0f;
    }
    unsigned left;
    if (factor == 0.0f || k.a == k.b) left = k.d;
    else if (factor == 1.0f && k.b == k.d) left = k.a;
    else if (factor == 1.0f && k.b == 2 && k.a == 2) left = k.d;
    else return;
    if (left > 1) return;
    k.blend = k.a = k.b = k.c = k.d = k.unit = 0;
    if (left == 1) k.write_rgb = 0;
    ++g_planned.unblended;
}

bool unit_does(const Draw &d) {
    const PixelKey k = d.pixel;
    if (k.date || k.alpha_bits || k.set_alpha || k.own || k.tone) return false;
    if (k.c == 0 ? alpha_of(d).most > 128 : k.c == 1 || d.fix > 1.0f) return false;
    const unsigned way = k.a << 4 | k.b << 2 | k.d;
    return way == (0u << 4 | 1u << 2 | 1u) || way == (1u << 4 | 0u << 2 | 0u) || way == (0u << 4 | 2u << 2 | 1u) || way == (1u << 4 | 2u << 2 | 2u) ||
           way == (2u << 4 | 0u << 2 | 1u) || way == (0u << 4 | 2u << 2 | 2u) || way == (1u << 4 | 2u << 2 | 0u);
}

bool only_adds(const Draw &d) {
    const PixelKey k = d.pixel;
    return k.blend && !k.special && !k.date && !k.alpha_bits && !k.set_alpha && !k.own && !k.tone && k.a == 0 && k.b == 2 && k.c == 0 && k.d == 1;
}

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
struct Trace {
    std::map<Handle, std::string> names;
    const char *const at = std::getenv("PS2_PLAN_TRACE");
    const std::uint64_t frame = at ? std::strtoull(at, nullptr, 10) : 0;
    bool on() const { return at && frame_count() - frame < 3; }
    void made(Handle h, std::uint32_t w, std::uint32_t height, bool depth) {
        if (at) names[h] = std::to_string(h) + (depth ? ":Z" : ":") + std::to_string(w) + "x" + std::to_string(height);
    }
    const char *name(Handle h) { return h ? names.count(h) ? names[h].c_str() : "picture" : "-"; }
} g_trace;
#define TRACE(...) do { if (g_trace.on()) std::fprintf(stderr, __VA_ARGS__); } while (0)
#else
#define TRACE(...) do {} while (0)
#endif

class Planner final : public Backend {
public:
    explicit Planner(Backend *to) : to_(*to) { turn_over(); }

    GpuVertex *vertices(std::uint32_t count, std::uint32_t &first) override {
        GpuVertex *const v = to_.vertices(count, first);
        if (v) vertices_ = v - first;
        return v;
    }
    std::uint16_t *indices(std::uint32_t count, std::uint32_t &first) override {
        std::uint16_t *const i = to_.indices(count, first);
        if (i) indices_ = i - first;
        return i;
    }
    Stream stream() override { return stream_ = to_.stream(); }
    Models models() override { return to_.models(); }
    Handle texture(Format format, std::uint32_t width, std::uint32_t height, const void *pixels, std::uint32_t stride, bool far) override {
        const Handle h = to_.texture(format, width, height, pixels, stride, far);
        if (h && h < 65536) {
            if (h >= formats_.size()) formats_.resize(h + 1, Format::Rgba8);
            formats_[h] = format;
        }
        return h;
    }
    ipu::film::Room film_room() override { return to_.film_room(); }
    Handle film(const std::uint8_t *pixels, std::uint32_t serial, std::uint32_t width, std::uint32_t height) override { return to_.film(pixels, serial, width, height); }
    std::uint32_t *palette(std::uint32_t colors, const std::uint32_t *rgba) override { return to_.palette(colors, rgba); }
    void free_texture(Handle h, bool idle) override {
        if (idle) to_.free_texture(h, idle);
        else later_[0].push_back(h);
    }
    void free_palette(std::uint32_t *p, std::uint32_t colors) override {
        to_.free_palette(p, colors);
        for (Twin &t : twins_)
            if (t.of == p) to_.free_palette(t.to, t.colors), t = Twin{};
    }
    Handle target(std::uint32_t width, std::uint32_t height, bool depth, std::uint32_t lines) override {
        Handle h = 0;
        if (!depth && width <= kRoomWidth && height <= 256 && !(height % kUnit) && lines == height) {
            std::size_t n = 0;
            while (n < small_.size() && small_[n].width) ++n;
            if (n == small_.size()) small_.emplace_back();
            small_[n] = Small{};
            small_[n].width = width, small_[n].height = height;
            h = kSmall | static_cast<Handle>(n);
        } else if ((h = to_.target(width, height, depth, lines)) && !depth) sizes_.push_back({h, width, height, lines});
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        g_trace.made(h, width, height, depth);
#endif
        return h;
    }
    bool awaited(Handle h) const {
        if (glimpse_.stage && (glimpse_.small == h || glimpse_.large == h || glimpse_.depth == h)) return true;
        for (std::uint64_t left = waiting_; left; left &= left - 1) {
            const List &l = lists_[__builtin_ctzll(left)];
            if (h & kSmall) {
                if (l.version >= 0 && versions_[l.version].target == h) return true;
                for (const int n : l.versions)
                    if (versions_[n].target == h) return true;
            } else if (l.color == h || l.depth == h || std::find(l.from.begin(), l.from.end(), h) != l.from.end()) return true;
        }
        return false;
    }
    void free_target(Handle h) override {
        if (awaited(h)) {
            release();
            all();
        }
        if (bound_ == h) bound_ = 0, list_ = -1;
        if (depth_ == h) depth_ = 0;
        if (h & kSmall) {
            Small &s = small_[h & ~kSmall];
            forget(s);
            leave(s.now);
            s = Small{};
            return;
        }
        std::erase_if(depths_, [h](const DepthUse &d) { return d.handle == h; });
        std::erase_if(sizes_, [h](const Size &s) { return s.handle == h; });
        const auto drawn_with = [&](const Book *b, std::uint32_t lists) {
            for (std::uint32_t n = 0; b && n < lists && !spoilt_; ++n) {
                const Kept &k = *b->lists[n];
                spoilt_ = k.color == h || k.depth == h;
                for (const Draw &d : k.draws) spoilt_ |= d.texture == h || d.other == h;
            }
        };
        if (keeping_) drawn_with(book_, book_->lists_used);
        drawn_with(last_, lists_kept_);
        if (shown_.target == h) shown_.target = 0;
        if (before_ == h) before_ = 0;
        to_.free_target(h);
    }
    void bind(Handle color, Handle depth, unsigned = 0) override {
        bound_ = color;
        depth_ = depth;
        list_ = -1;
        unpin();
    }
    void as_before(Handle target, unsigned n) override {
        if (!(target & kSmall)) return;
        release();
        Small &s = small_[target & ~kSmall];
        if (s.turn == turn_ || n >= s.versions.size() || s.versions[n] < 0 || s.versions[n] == s.now) return;
        const int old = std::exchange(s.now, s.versions[n]);
        versions_[s.now].current = true;
        leave(old);
        if (bound_ == target) list_ = -1;
    }
    void anew(Handle h) override {
        DepthUse &use = depth_use(h);
        use.fresh |= use.written;
        use.written = false, use.wanted = 0;
    }
    void like(Handle depth, Handle of) override {
        DepthUse &use = depth_use(depth);
        use.like = of, use.like_turn = turn_;
    }
    void unwanted(Handle target) override {
        if (glimpse_.stage && glimpse_.small == target) glimpse_.stage = 0, asked_ = 0;
    }
    Handle renew(Handle target) override {
        if (!target || target != bound_ || !(target & kSmall)) return 0;
        if (glimpse_.stage == 1 && glimpse_.small == target) {
            glimpse_.stage = 2;
            return kAsked;
        }
        release();
        Small &s = small_[target & ~kSmall];
        if (s.now < 0) return 0;
        std::uint32_t first_vertex = 0, first_index = 0;
        if (!corners(s, first_vertex, first_index, 0x80808080u)) return 0;
        const int old = s.now, next = version_of(target);
        if (next < 0) return 0;
        unpin();
        pinned_ = old;
        versions_[old].current = false;
        versions_[next].current = true;
        s.now = next;
        list_ = -1;
        ++g_planned.moved;
        Draw d;
        d.pixel.texture = d.pixel.function = d.pixel.texture_alpha = d.pixel.write_rgb = d.pixel.write_a = d.pixel.straight = 1;
        d.texture = kVersion | static_cast<Handle>(old);
        d.from_target = d.covers = d.edge[0] = d.edge[1] = true;
        d.scale[0] = d.scale[1] = 1.0f / 16.0f;
        d.texture_scale[0] = d.texture_scale[1] = 1.0f;
        d.first_vertex = first_vertex, d.first_index = first_index, d.indices = 6;
        draw(d);
        return d.texture;
    }

    void draw(const Draw &d) override { draw(d, d); }
    void draw(const Draw &d, const Each &r) override {
        if (!bound_ || !r.indices) return;
        const auto whole = [&] { return Draw(d, r); };
        if (d.from_target && !releasing_ && (glimpse_.stage || (bound_ & kSmall)) && r.indices <= 24 && !r.view && glimpse(whole())) return;
        if (glimpse_.stage && !((bound_ & kSmall) && bound_ != glimpse_.small && !d.from_target)) release();
        if (d.texture == kAsked) {
            if (!asked_) return;
            Draw again = whole();
            again.texture = asked_;
            return draw(again, again);
        }
        if (squares_on_ && bound_ == squares_on_ && list_ >= 0 && !marks(whole())) list_ = -1;
        if (own_part_.draw && d.depth == Depth::Always && !(bound_ & kSmall) && marks(whole())) own_part_.draw = 0;
        const bool deep = depth_ && (d.depth != Depth::Always || d.depth_write);
        if (bound_ & kSmall) {
            Small &s = small_[bound_ & ~kSmall];
            if (d.scissor[0] <= d.scissor[2]) {
                s.new_right = std::max(s.new_right, d.scissor[2] ? std::min<std::uint32_t>(d.scissor[2], s.width) : s.width);
                s.new_bottom = std::max(s.new_bottom, d.scissor[3] ? std::min<std::uint32_t>(d.scissor[3], s.height) : s.height);
                s.right = std::max(s.right, s.new_right), s.bottom = std::max(s.bottom, s.new_bottom);
            }
            s.drawn = true;
            if (s.width == 64 && s.height == 32) TRACE("[plan]   small draw to %u key %08X window %u %u %u %u, %u indices, across %u, right %u new %u\n", bound_, d.pixel.bits, d.scissor[0], d.scissor[1], d.scissor[2], d.scissor[3], r.indices, static_cast<unsigned>(d.across), s.right, s.new_right);
        }
        int looked = -1;
        Handle large = 0;
        if (d.from_target && !d.pixel.own && d.texture) {
            if (d.texture & kVersion) looked = static_cast<int>(d.texture & ~kVersion);
            else if (d.texture & kSmall) {
                if ((looked = content_of(d.texture)) < 0) return;
            } else large = d.texture;
        }
        if (newer_) {
            if (bound_ == shown_.target) newer_ = false;
            else if (large == shown_.target) large = other_.handle;
        }
        if (!(bound_ & kSmall) && (means_turn_ == turn_ || (r.covers && large)) && repeats(whole(), large)) return;
        for (int tries = 0; tries < 4; ++tries) {
            const int k = list_ >= 0 ? list_ : list_for(whole());
            if (k < 0) return;
            List &l = lists_[k];
            if (deep && !(l.depth == depth_ || with_depth(k, whole()))) continue;
            if (looked >= 0 && !look(k, looked)) continue;
            if (large && !look(k, large)) continue;
            list_ = k;
            l.tone |= d.pixel.tone;
            l.again = false;
            if (r.covers) l.wide.push_back(static_cast<std::uint16_t>(l.draws.size()));
            Draw &mine = l.draws.emplace_back(d, r);
            if (own_part_.draw && marks(mine)) narrow(mine);
            if (looked >= 0) mine.texture = kVersion | static_cast<Handle>(looked);
            else if (large) mine.texture = large;
            if (r.view) {
                Book &b = *book_;
                if (!b.views_used || seen_ != r.view_serial) {
                    if (b.views_used == b.views.size()) b.views.push_back(std::make_unique<View>());
                    copy_words(b.views[b.views_used++].get(), r.view, static_cast<std::uint32_t>(r.view->bytes()));
                    seen_ = r.view_serial;
                }
                mine.view = b.views[b.views_used - 1].get();
            }
            return;
        }
    }

    void write(Handle target, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height, const std::uint32_t *rgba) override {
        release();
        all();
        if (target & kSmall)
            if (const int n = small_[target & ~kSmall].now; n >= 0) versions_[n].print = 0;
        if (const Handle h = there(target)) to_.write(h, x, y, width, height, rgba);
    }
    void read(Handle target, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height, std::uint32_t *rgba, bool wait) override {
        if (wait) release(), all();
        if (const Handle h = there(target)) to_.read(h, x, y, width, height, rgba, wait);
        else std::fill_n(rgba, static_cast<std::size_t>(width) * height, (target & kSmall) && small_[target & ~kSmall].now >= 0 ? versions_[small_[target & ~kSmall].now].blank : 0u);
    }
    void tone(const std::uint32_t *rgb) override {
        std::uint64_t which = 0;
        each(waiting_, [&](int k) { if (lists_[k].tone) which |= bit(k); });
        hand_on(which);
        to_.tone(rgb);
        std::memcpy(tone_, rgb, sizeof tone_);
        curved_ = true;
        for (int n = 0; n < 256 && curved_; ++n) {
            const float x = static_cast<float>(n) / 255.0f, y = std::clamp((((kCurve[3] * x + kCurve[2]) * x + kCurve[1]) * x + kCurve[0]) * x, 0.0f, 1.0f) * 255.0f;
            for (int c = 0; c < 24; c += 8) curved_ &= std::fabs(y - static_cast<float>(rgb[n] >> c & 255u)) < 2.6f;
        }
    }
    void present(Handle target, float x, float y, float width, float height) override {
        release();
        all();
        const Handle h = there(target);
        if (h) to_.present(h, x, y, width, height);
        if (h != shown_.target) before_ = shown_.target;
        shown_ = {h, x, y, width, height};
        newer_ = false;
    }
    std::uint32_t next_frame() override {
        release();
        all();
        squares_on_ = 0;
        g_lamps_asked.store(std::exchange(asking_, 0u), std::memory_order_relaxed);
        for (const Handle h : later_[1]) to_.free_texture(h, false);
        later_[1].clear();
        later_[0].swap(later_[1]);
        bound_ = depth_ = 0;
        unpin();
        for (Small &s : small_)
            if (!s.versions.empty() && s.turn + 4 < turn_) forget(s);
        for (std::uint64_t &room : freed_) taken_[&room - freed_] &= ~std::exchange(room, 0ull);
        for (Small &s : small_) {
            if (!std::exchange(s.drawn, false) || ++s.pictures < 16) continue;
            s.right = std::exchange(s.new_right, 0), s.bottom = std::exchange(s.new_bottom, 0), s.pictures = 0;
        }
        ++turn_;
        lists_kept_ = keeping_ ? book_->lists_used : 0;
        keeping_ = keep_wanted_;
        ends_[++number_ % std::size(ends_)] = book_->picture = to_.next_frame();
        turn_over();
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (static const char *const many = std::getenv("PS2_PLAN_MANY"); many) {
            static Planned before;
            if (g_planned.scenes < before.scenes) before = Planned{};
            if (g_planned.scenes - before.scenes >= std::strtoul(many, nullptr, 10)) std::fprintf(stderr, "[many] frame %llu: %u scenes, %u times to another place, %u lamps asked for at once, %u softened\n", static_cast<unsigned long long>(frame_count()), g_planned.scenes - before.scenes, g_planned.moved - before.moved, g_planned.glimpses - before.glimpses, g_planned.softened - before.softened);
            before = g_planned;
        }
#endif
        held_ = lists_kept_ ? number_ : 0;
        return number_;
    }
    std::uint32_t finished() override {
        for (const std::uint32_t done = to_.finished(); finished_ != number_ && finished_ + 1 != held_ && static_cast<std::int32_t>(ends_[(finished_ + 1) % std::size(ends_)] - done) <= 0;) ++finished_;
        return finished_;
    }
    void keep(bool yes) override { keep_wanted_ = yes; }
    bool once_more(std::uint32_t of, unsigned later) override {
        const bool made = later && held_ && shown_.target && in_between(of, later);
        held_ = 0, lists_kept_ = 0;
        return made;
    }

    Handle part(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override { return 0; }
    void together(std::uint32_t, std::uint32_t, std::uint32_t, bool) override {}

private:
    static constexpr Handle kVersion = 0x80000000u, kSmall = 0x40000000u;
#ifdef PS2_VERSIONS
    static constexpr int kLists = 64, kVersions = PS2_VERSIONS;
#else
    static constexpr int kLists = 64, kVersions = 256;
#endif
    static constexpr std::uint32_t kUnit = 32, kUnits = kRoomRows / kUnit;
    static_assert(kUnits == 64);

    struct Small {
        std::uint32_t width = 0, height = 0;
        int now = -1;
        std::uint32_t right = 0, bottom = 0;
        std::uint32_t new_right = 0, new_bottom = 0, pictures = 0;
        bool drawn = false;
        std::uint32_t last = 0;
        std::uint32_t turn = 0;
        std::vector<int> versions;
    };
    struct Version {
        Handle target = 0;
        std::int8_t room = -1;
        std::uint8_t unit = 0, units = 0;
        bool used = false, current = false, kept = false;
        bool shown = false;
        std::int16_t list = -1;
        std::uint16_t lookers = 0;
        Handle here = 0;
        std::uint32_t turn = 0;
        std::uint32_t print = 0;
        std::uint32_t blank = 0;
    };
    struct Square {
        float x0, y0, x1, y1, z;
        float u = 0, v = 0, across = 0, down = 0;
        std::uint16_t draw = 0;
        float strength = 1;
    };
    struct List {
        Handle color = 0;
        int version = -1;
        Handle depth = 0;
        bool clears = false, own = false;
        bool tone = false;
        bool again = false;
        std::uint32_t serial = 0;
        std::uint64_t before = 0;
        std::vector<Draw> draws;
        std::vector<std::uint16_t> wide;
        std::vector<int> versions;
        std::vector<Handle> from;
        Handle squares_of = 0;
        std::vector<Square> squares;
    };
    struct DepthUse {
        Handle handle = 0;
        bool written = false;
        bool fresh = false;
        Handle like = 0;
        std::uint32_t like_turn = 0;
        std::uint32_t wanted = 0;
    };

    static std::uint64_t bit(int k) { return 1ull << k; }
    template <class F> static void each(std::uint64_t which, const F &f) {
        for (; which; which &= which - 1) f(__builtin_ctzll(which));
    }

    int version_of(Handle target) {
        for (int tries = 0; tries < 2; ++tries) {
            for (int n = 0; n < kVersions; ++n) {
                Version &v = versions_[n];
                if (v.used) continue;
                v = Version{};
                v.target = target;
                v.units = static_cast<std::uint8_t>(small_[target & ~kSmall].height / kUnit);
                v.used = true;
                return n;
            }
            for (Small &s : small_) forget(s);
        }
        return -1;
    }
    int content_of(Handle target) {
        Small &s = small_[target & ~kSmall];
        s.last = turn_;
        if (s.now < 0 && (s.now = version_of(target)) >= 0) versions_[s.now].current = true;
        return s.now;
    }
    void let_go(int n) {
        Version &v = versions_[n];
        if (!v.used || v.current || v.kept || v.lookers || v.list >= 0 || n == pinned_) return;
        if (v.room >= 0) vacate(v);
        v = Version{};
    }
    void vacate(const Version &v) {
        if (keeping_ && v.shown) freed_[v.room] |= run(v.unit, v.units);
        else taken_[v.room] &= ~run(v.unit, v.units);
    }
    bool really_vacate() {
        std::uint64_t any = 0;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (static const bool tell = std::getenv("PS2_BETWEEN_TELL"); tell)
            for (int r = 0; r < static_cast<int>(kRooms); ++r) std::fprintf(stderr, "[between] frame %llu, no room: %d is taken %016llX, of that free later %016llX\n", static_cast<unsigned long long>(frame_count()), r, static_cast<unsigned long long>(taken_[r]), static_cast<unsigned long long>(freed_[r]));
#endif
        for (std::uint64_t &room : freed_) any |= room, taken_[&room - freed_] &= ~std::exchange(room, 0ull);
        if (any) spoilt_ = true;
        return any;
    }
    void leave(int n) {
        if (n < 0) return;
        versions_[n].current = false;
        let_go(n);
    }
    void forget(Small &s) {
        for (const int n : std::exchange(s.versions, {})) {
            if (n < 0) continue;
            versions_[n].kept = false;
            let_go(n);
        }
    }
    void unpin() {
        if (pinned_ < 0) return;
        const int n = std::exchange(pinned_, -1);
        let_go(n);
    }
    static std::uint64_t run(std::uint32_t unit, std::uint32_t units) { return (units >= 64 ? ~0ull : (1ull << units) - 1) << unit; }
    bool room_for(std::uint32_t units, int &room, std::uint32_t &unit) const {
        for (room = 0; room < static_cast<int>(kRooms); ++room)
            for (unit = 0; unit + units <= kUnits; ++unit)
                if (!(taken_[room] & run(unit, units))) return true;
        return false;
    }
    bool find_room(std::uint32_t units, int &room, std::uint32_t &unit) {
        if (room_for(units, room, unit)) return true;
        if (really_vacate() && room_for(units, room, unit)) return true;
        for (;;) {
            Small *oldest = nullptr;
            for (Small &s : small_)
                if (s.width && s.now >= 0 && versions_[s.now].room >= 0 && !versions_[s.now].lookers && versions_[s.now].list < 0 && s.last + 8 < turn_ && (!oldest || s.last < oldest->last)) oldest = &s;
            if (!oldest) break;
            forget(*oldest);
            leave(std::exchange(oldest->now, -1));
            really_vacate();
            if (room_for(units, room, unit)) return true;
        }
        for (Small &s : small_) forget(s);
        really_vacate();
        return room_for(units, room, unit);
    }
    void settle(Version &v, int room, std::uint32_t unit) {
        v.room = static_cast<std::int8_t>(room);
        v.unit = static_cast<std::uint8_t>(unit);
        taken_[room] |= run(unit, v.units);
    }
    Handle here(int n) {
        Version &v = versions_[n];
        if (v.room < 0) return 0;
        if (v.turn != turn_ || !v.here) {
            const Small &s = small_[v.target & ~kSmall];
            v.here = to_.part(static_cast<std::uint32_t>(v.room), v.unit * kUnit, s.width, s.height);
            v.turn = turn_;
        }
        return v.here;
    }
    Handle there(Handle target) {
        if (!(target & kSmall)) return target;
        const int n = small_[target & ~kSmall].now;
        return n < 0 ? 0 : here(n);
    }

    int new_list() {
        if (!~waiting_) all();
        const int k = __builtin_ctzll(~waiting_);
        List &l = lists_[k];
        l.color = l.depth = 0;
        l.version = -1;
        l.clears = l.own = l.tone = l.again = false;
        l.serial = ++serial_;
        l.before = 0;
        l.draws.clear(), l.wide.clear(), l.versions.clear(), l.from.clear(), l.squares.clear();
        l.squares_of = 0;
        waiting_ |= bit(k);
        return k;
    }
    std::uint64_t who_looks(int version) const {
        std::uint64_t which = 0;
        each(waiting_, [&](int k) { if (std::find(lists_[k].versions.begin(), lists_[k].versions.end(), version) != lists_[k].versions.end()) which |= bit(k); });
        return which;
    }
    std::uint64_t who_looks(Handle large) const {
        std::uint64_t which = 0;
        each(waiting_, [&](int k) { if (lists_[k].color != large && std::find(lists_[k].from.begin(), lists_[k].from.end(), large) != lists_[k].from.end()) which |= bit(k); });
        return which;
    }
    int list_for(const Draw &d) {
        if (bound_ & kSmall) {
            int n = content_of(bound_);
            if (n < 0) return -1;
            if (versions_[n].lookers) {
                const int next = begins(d) ? version_of(bound_) : -1;
                if (next >= 0) {
                    versions_[n].current = false;
                    versions_[next].current = true;
                    small_[bound_ & ~kSmall].now = n = next;
                    ++g_planned.moved;
                } else hand_on(who_looks(n));
            }
            if (versions_[n].list >= 0) return versions_[n].list;
            if (Version &v = versions_[n]; v.room >= 0 && begins(d)) {
                vacate(v);
                v.room = -1, v.here = 0;
            }
            const int k = new_list();
            lists_[k].version = n;
            versions_[n].list = static_cast<std::int16_t>(k);
            Small &s = small_[bound_ & ~kSmall];
            if (s.turn != turn_) s.turn = turn_, forget(s);
            if (s.versions.size() < 8 && !versions_[n].kept) s.versions.push_back(n), versions_[n].kept = true;
            if (versions_[n].room < 0 && !begins(d)) empty(k);
            return k;
        }
        if (std::uint64_t which = who_looks(bound_)) {
            if (Square mine; marks(d) && square_of(d, mine)) {
                const Square all = mine;
                each(which, [&](int k) { if (lists_[k].squares_of == bound_ && make_way(mine, lists_[k])) which &= ~bit(k); });
                if (!which && (mine.x0 != all.x0 || mine.x1 != all.x1 || mine.y0 != all.y0 || mine.y1 != all.y1)) {
                    own_part_ = {mine.x0 > all.x0 ? mine.x0 : -1e9f, mine.y0 > all.y0 ? mine.y0 : -1e9f, mine.x1 < all.x1 ? mine.x1 : 1e9f, mine.y1 < all.y1 ? mine.y1 : 1e9f, 0};
                    own_part_.draw = 1;
                }
            }
            if (which) {
                TRACE("[plan]   %s goes out before something is drawn to it again\n", g_trace.name(bound_));
                hand_on(which);
            }
        }
        int found = -1;
        each(waiting_, [&](int k) { if (lists_[k].color == bound_) found = k; });
        if (found >= 0) {
            if (lists_[found].again && begins(d)) wipe(found);
            return found;
        }
        const int k = new_list();
        lists_[k].color = bound_;
        return k;
    }

    bool repeats(const Draw &d, Handle of) {
        Mean *mean = nullptr;
        for (Mean &m : means_)
            if (m.to == bound_ && m.turn == turn_) mean = &m;
        if (!mean && !(d.covers && of)) return false;
        const PixelKey k = d.pixel;
        const bool whole = d.covers && of && of != bound_ && plain(k) && k.texture && !k.function && k.straight && !k.fog && k.write_rgb && d.depth == Depth::Always && !d.depth_write;
        const bool over = k.blend && k.a == 0 && k.b == 1 && k.c == 2 && k.d == 1;
        if (whole && (!k.blend || (over && d.fix > 0.998f))) {
            for (Mean &m : means_)
                if (!mean && (!m.to || m.turn != turn_)) mean = &m;
            if (!mean) mean = &means_[means_used_++ % std::size(means_)];
            *mean = {bound_, of, 1, turn_, serial_};
            means_turn_ = turn_;
            return false;
        }
        if (!mean) return false;
        bool anew = false;
        each(waiting_, [&](int n) { anew |= lists_[n].color == of && lists_[n].serial > mean->serial; });
        if (!whole || !over || !anew || mean->of != of || !near(d.fix * static_cast<float>(mean->count + 1), 1, 0.06f)) {
            *mean = {};
            return false;
        }
        ++mean->count;
        mean->serial = serial_;
        each(waiting_, [&](int n) { if (lists_[n].color == of) lists_[n].again = true; });
        each(waiting_, [&](int n) { if (lists_[n].again) pointless(n); });
        ++g_planned.again;
        return true;
    }
    void pointless(int k) {
        for (const Handle h : lists_[k].from)
            each(waiting_, [&](int n) { if (lists_[n].color == h && !(who_looks(h) & ~bit(k))) lists_[n].again = true; });
    }
    void wipe(int k) {
        List &l = lists_[k];
        for (const int n : l.versions) {
            --versions_[n].lookers;
            let_go(n);
        }
        l.draws.clear(), l.wide.clear(), l.versions.clear(), l.from.clear(), l.squares.clear();
        l.squares_of = 0;
        l.clears = l.own = l.tone = l.again = false;
        l.depth = 0;
        l.before = 0;
        l.serial = ++serial_;
    }
    bool corners(const Small &s, std::uint32_t &first_vertex, std::uint32_t &first_index, std::uint32_t paint) {
        GpuVertex *const v = vertices(4, first_vertex);
        std::uint16_t *const i = v ? indices(6, first_index) : nullptr;
        if (!i) return false;
        for (int k = 0; k < 4; ++k) {
            v[k] = GpuVertex{static_cast<std::uint16_t>((k & 1) ? s.width * 16 : 0), static_cast<std::uint16_t>((k & 2) ? s.height * 16 : 0), 0.0f, 0, 0, 0, 0, (k & 1) ? 1.0f : 0.0f, (k & 2) ? 1.0f : 0.0f, 1.0f, 0, {}};
            std::memcpy(&v[k].r, &paint, 4);
        }
        static const std::uint16_t order[6] = {0, 1, 2, 2, 1, 3};
        std::memcpy(i, order, sizeof order);
        return true;
    }
    void empty(int k) {
        Draw d;
        const Version &v = versions_[lists_[k].version];
        if (!corners(small_[v.target & ~kSmall], d.first_vertex, d.first_index, v.blank)) return;
        d.pixel.write_rgb = d.pixel.write_a = 1;
        d.covers = true;
        d.scale[0] = d.scale[1] = 1.0f / 16.0f;
        d.indices = 6;
        lists_[k].draws.push_back(d);
    }
    bool all_of_it(const Draw &d) const {
        if (d.covers) return true;
        if (!(bound_ & kSmall)) return false;
        const Small &s = small_[bound_ & ~kSmall];
        return s.right && d.across >= s.right && (!d.pixel.scissor || (!d.scissor[0] && !d.scissor[1] && d.scissor[2] >= s.right && d.scissor[3] >= s.bottom));
    }
    bool begins(const Draw &d) const {
        const PixelKey k = d.pixel;
        return d.depth == Depth::Always && k.write_rgb && k.write_a && !k.alpha_test && !k.date && !k.lines && !k.alpha_bits && !k.tone && !k.own &&
               !(k.blend && (k.a == 1 || k.b == 1 || k.d == 1 || k.c == 1)) && all_of_it(d);
    }
    bool clears(const Draw &d) const {
        const PixelKey k = d.pixel;
        return d.depth == Depth::Always && d.depth_write && !k.alpha_test && !k.date && !k.lines && all_of_it(d);
    }
    DepthUse &depth_use(Handle h) {
        for (DepthUse &d : depths_)
            if (d.handle == h) return d;
        return depths_.emplace_back(DepthUse{h});
    }
    bool with_depth(int k, const Draw &d) {
        List &l = lists_[k];
        if (l.depth) {
            hand_on(bit(k));
            return false;
        }
        DepthUse &use = depth_use(depth_);
        l.depth = depth_;
        l.clears = clears(d);
        if (!l.clears && l.version >= 0) {
            TRACE("[plan]   the depths in %s are wanted later\n", g_trace.name(depth_));
            use.wanted = turn_;
        }
        const bool wanted = use.wanted && turn_ - use.wanted < 300;
        l.own = l.clears && l.version >= 0 && versions_[l.version].room < 0 && !wanted;
        if (l.version >= 0) TRACE("[plan]   depths for %s in %s: cleared %d, has a place %d, wanted %d; covers %d across %u right %u bottom %u depth %d%s\n", g_trace.name(versions_[l.version].target), g_trace.name(depth_), l.clears, versions_[l.version].room >= 0, wanted, d.covers, d.across, small_[versions_[l.version].target & ~kSmall].right, small_[versions_[l.version].target & ~kSmall].bottom, static_cast<int>(d.depth), d.depth_write ? "w" : "");
        if (l.own) return true;
        std::uint64_t others = 0;
        each(waiting_, [&](int n) { if (n != k && lists_[n].depth == depth_ && !lists_[n].own) others |= bit(n); });
        if (!others) return true;
        hand_on(others);
        return waiting_ & bit(k);
    }
    void order(int k, int first) {
        const std::uint64_t more = lists_[first].before | bit(first);
        if (!(more & ~lists_[k].before)) return;
        lists_[k].before |= more;
        each(waiting_, [&](int n) { if (lists_[n].before & bit(k)) lists_[n].before |= lists_[k].before; });
    }
    bool look(int k, int version) {
        List &l = lists_[k];
        if (l.version == version || std::find(l.versions.begin(), l.versions.end(), version) != l.versions.end()) return true;
        if (versions_[version].list < 0 && versions_[version].room < 0) {
            if (!~waiting_) {
                all();
                return false;
            }
            const int nothing = new_list();
            lists_[nothing].version = version;
            versions_[version].list = static_cast<std::int16_t>(nothing);
            empty(nothing);
        }
        if (const int first = versions_[version].list; first >= 0) {
            if (lists_[first].before & bit(k)) {
                hand_on(bit(first));
                return false;
            }
            order(k, first);
        }
        l.versions.push_back(version);
        ++versions_[version].lookers;
        return true;
    }
    bool look(int k, Handle large) {
        List &l = lists_[k];
        if (l.color == large || std::find(l.from.begin(), l.from.end(), large) != l.from.end()) return true;
        int first = -1;
        each(waiting_, [&](int n) { if (lists_[n].color == large) first = n; });
        if (first >= 0) {
            if (lists_[first].before & bit(k)) {
                hand_on(bit(first));
                return false;
            }
            order(k, first);
        }
        l.from.push_back(large);
        return true;
    }

    void all() { hand_on(waiting_); }

    void gone(int k) {
        List &l = lists_[k];
        waiting_ &= ~bit(k);
        each(waiting_, [&](int n) { lists_[n].before &= ~bit(k); });
        for (const int n : l.versions) {
            --versions_[n].lookers;
            let_go(n);
        }
        l.versions.clear();
        if (l.version >= 0) {
            versions_[l.version].list = -1;
            let_go(l.version);
        }
    }

    struct Map {
        float at[2], across[2], down[2];
        float left, top, right, bottom;
    };
    bool map_of(const Draw &d, Map &m, std::uint32_t *colour = nullptr) const {
        if (d.view || d.indices < 6) return false;
        const GpuVertex *const v = (d.stream ? stream_.vertices : vertices_) + d.first_vertex;
        const std::uint16_t *const i = (d.stream ? stream_.indices : indices_) + d.first_index;
        if (!v || !i) return false;
        float x[6], y[6], s[6], t[6];
        for (int n = 0; n < 6; ++n) {
            const GpuVertex &g = v[i[n]];
            std::uint32_t paint;
            std::memcpy(&paint, &g.r, 4);
            if (colour && !n) *colour = paint;
            if (g.q == 0 || (d.pixel.function == 0 && paint != (colour ? *colour : 0x80808080u))) return false;
            x[n] = static_cast<float>(g.x) * d.scale[0] + d.offset[0] + 0.5f, y[n] = static_cast<float>(g.y) * d.scale[1] + d.offset[1] + 0.5f;
            s[n] = g.s / g.q * d.texture_scale[0] + d.texture_offset[0], t[n] = g.t / g.q * d.texture_scale[1] + d.texture_offset[1];
        }
        const float x1 = x[1] - x[0], y1 = y[1] - y[0], x2 = x[2] - x[0], y2 = y[2] - y[0], area = x1 * y2 - x2 * y1;
        if (area > -1.0f && area < 1.0f) return false;
        const auto solve = [&](const float (&c)[6], int k) {
            const float c1 = c[1] - c[0], c2 = c[2] - c[0];
            m.across[k] = (c1 * y2 - c2 * y1) / area, m.down[k] = (c2 * x1 - c1 * x2) / area;
            m.at[k] = c[0] - x[0] * m.across[k] - y[0] * m.down[k];
        };
        solve(s, 0), solve(t, 1);
        for (int n = 3; n < 6; ++n)
            if (std::abs(m.at[0] + x[n] * m.across[0] + y[n] * m.down[0] - s[n]) > 0.02f || std::abs(m.at[1] + x[n] * m.across[1] + y[n] * m.down[1] - t[n]) > 0.02f) return false;
        m.left = *std::min_element(x, x + 6), m.right = *std::max_element(x, x + 6), m.top = *std::min_element(y, y + 6), m.bottom = *std::max_element(y, y + 6);
        return true;
    }

    bool plain_copy(const Draw &d, int from) const { return d.covers && d.texture == (kVersion | static_cast<Handle>(from)) && d.pixel.function == 1 && !d.pixel.blend && !d.pixel.lines; }
    bool opaque(const Draw &d, unsigned lines, float size) const {
        const PixelKey k = d.pixel;
        return k.texture && !k.blend && !k.alpha_test && !k.date && k.lines == lines && k.write_rgb && k.write_a && !k.alpha_bits && !k.special &&
               (!k.scissor || (!d.scissor[0] && !d.scissor[1] && static_cast<float>(d.scissor[2]) == size && static_cast<float>(d.scissor[3]) >= size * 3));
    }
    static bool near(float a, float b, float by) { return std::abs(a - b) <= by; }
    bool goes_up(const Draw &d, float size, float wide, float high) const {
        Map m;
        return opaque(d, 0, size) && map_of(d, m) && near(m.across[0] * size * wide, 1, 0.02f) && near(m.down[0], 0, 0.0005f) && near(m.across[1], 0, 0.0005f) && near(m.down[1] * size * 3 * high, 2, 0.02f) && near(m.at[1] * 3 * high, 1, 0.03f) && near(m.top, 0, 0.6f) && near(m.bottom, size, 0.6f);
    }
    bool goes_down(const Draw &d, unsigned lines, float size, float wide, float high, float part, float &angle) const {
        Map m;
        if (!opaque(d, lines, size) || !map_of(d, m)) return false;
        m.at[0] *= wide, m.across[0] *= wide, m.down[0] *= wide;
        m.at[1] *= high, m.across[1] *= high, m.down[1] *= high;
        const float c = m.across[0] * size, s = m.down[0] * size * 2, c2 = m.down[1] * size * 2 * part, s2 = m.across[1] * size * part;
        if (!near(c, c2, 0.04f) || !near(s, -s2, 0.04f) || !near(c * c + s * s, 1, 0.06f)) return false;
        angle = std::atan2(s, c);
        const float u = m.at[0] + size * 0.5f * m.across[0] + size * 2 * m.down[0], v = (m.at[1] + size * 0.5f * m.across[1] + size * 2 * m.down[1]) * part;
        return near(u, 0.5f, 0.03f) && near(v, 0.5f, 0.03f);
    }
    int waits(int version, int by) const {
        const Version &v = versions_[version];
        return v.list >= 0 && v.list != by && v.lookers == 1 && !v.current ? v.list : -1;
    }
    int looks_back(const List &l) const { return l.draws.size() == 2 && (l.draws[0].texture & kVersion) ? static_cast<int>(l.draws[0].texture & ~kVersion) : -1; }
    static bool is_tall(const Small &s) { return s.height == s.width * 3 || (s.height == 96 && s.width == 64); }
    void smear(int k, std::uint64_t &which) {
        List &l = lists_[k];
        const Small &shape = small_[versions_[l.version].target & ~kSmall];
        if (!is_tall(shape) || l.draws.size() != 2) return;
        std::uint32_t across = shape.height / 3;
        if (const Draw &up = l.draws[1]; up.pixel.scissor && up.scissor[2] && up.scissor[2] < across && up.scissor[3] >= up.scissor[2] * 3u) across = up.scissor[2];
        const float size = static_cast<float>(across), wide = static_cast<float>(shape.width) / size, high = static_cast<float>(shape.height) / (size * 3);
        int chain[40], n = 0, at = k;
        float all = 0, angle = 0;
        Draw first;
        for (;;) {
            int from = looks_back(lists_[at]);
            if (from < 0 || !plain_copy(lists_[at].draws[0], from) || lists_[at].draws[1].texture != lists_[at].draws[0].texture || !goes_up(lists_[at].draws[1], size, wide, high)) return;
            int list = waits(from, at);
            if (list < 0 || n + 3 > 40) return;
            const List &turned = lists_[list];
            const std::size_t extra = turned.draws.size() == 3 && !turned.draws[0].from_target && plain(turned.draws[0].pixel) && !turned.draws[0].pixel.blend ? 1 : 0;
            if (turned.draws.size() != 2 + extra) return;
            chain[n++] = list;
            if (const Draw &one = turned.draws[extra]; extra || !(one.texture & kVersion)) {
                const Draw &other = turned.draws[extra + 1];
                if (one.from_target || one.texture != other.texture || one.palette != other.palette || !goes_down(one, 0, size, 1, 1, 1, angle) || !near(angle, 0, 0.01f) || !goes_down(other, 2, size, 1, 1, 1, angle)) return;
                all += angle;
                first = one;
                break;
            }
            from = looks_back(turned);
            if (!plain_copy(turned.draws[0], from) || turned.draws[1].texture != turned.draws[0].texture || !goes_down(turned.draws[1], 2, size, wide, high, 3, angle)) return;
            all += angle;
            at = list, list = waits(from, at);
            if (list < 0) return;
            chain[n++] = list;
            const List &still = lists_[list];
            from = looks_back(still);
            if (from < 0 || !plain_copy(still.draws[0], from) || still.draws[1].texture != still.draws[0].texture || !goes_down(still.draws[1], 0, size, wide, high, 3, angle) || !near(angle, 0, 0.01f)) return;
            at = list, list = waits(from, at);
            if (list < 0) return;
            chain[n++] = list, at = list;
        }
        Draw d = first;
        GpuVertex *const v = vertices(4, d.first_vertex);
        std::uint16_t *const i = v ? indices(6, d.first_index) : nullptr;
        if (!i) return;
        for (int c = 0; c < 4; ++c) v[c] = GpuVertex{static_cast<std::uint16_t>((c & 1) ? across * 16 : 0), static_cast<std::uint16_t>((c & 2) ? across * 16 : 0), 0.0f, 128, 128, 128, 128, (c & 1) ? 1.0f : 0.0f, (c & 2) ? 1.0f : 0.0f, 1.0f, 0, {}};
        static const std::uint16_t order[6] = {0, 1, 2, 2, 1, 3};
        std::memcpy(i, order, sizeof order);
        d.pixel = PixelKey{};
        d.pixel.texture = d.pixel.texture_alpha = d.pixel.write_rgb = d.pixel.write_a = d.pixel.straight = d.pixel.special = 1;
        d.indices = 6, d.stream = false, d.covers = false, d.across = 0, d.linear = true;
        d.scale[0] = d.scale[1] = 1.0f / 16.0f, d.scale[2] = 0;
        d.offset[0] = d.offset[1] = -0.5f, d.offset[2] = 0;
        d.texture_scale[0] = d.texture_scale[1] = 1, d.texture_offset[0] = d.texture_offset[1] = 0;
        d.edge[0] = d.edge[1] = true;
        d.clamp[0] = std::cos(all / 15), d.clamp[1] = std::sin(all / 15), d.clamp[2] = d.clamp[3] = 0;
        TRACE("[plan]   a wheel in %d lists is one draw: %.1f degrees\n", n + 1, static_cast<double>(all) * 57.29578);
        l.draws.assign(1, d);
        for (const int from : l.versions) --versions_[from].lookers;
        l.versions.clear();
        for (int c = 0; c < n; ++c) gone(chain[c]), which &= ~bit(chain[c]);
        ++g_planned.smeared;
    }

#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
    static bool exact() {
        static const bool e = std::getenv("PS2_EXACT_TONE");
        return e;
    }
#else
    static constexpr bool exact() { return false; }
#endif
    struct Twin { const std::uint32_t *of = nullptr; std::uint32_t *to = nullptr; std::uint32_t colors = 0, last = 0; } twins_[16];
    static constexpr unsigned kClouds = 32;
    static std::uint32_t along(std::uint32_t rgba, float one) {
        const auto part = [&](unsigned shift) {
            const float v = std::pow(static_cast<float>(rgba >> shift & 255u) / one, 0.8175f) * one;
            return static_cast<std::uint32_t>(std::min(v + 0.5f, 255.0f)) << shift;
        };
        return part(0) | part(8) | part(16) | (rgba & 0xFF000000u);
    }
    std::uint32_t colors_of(Handle h) const { return h >= formats_.size() || formats_[h] == Format::Rgba8 ? 0 : formats_[h] == Format::Index8 ? 256 : 16; }
    static bool cloud(const Draw &d, bool flat) {
        const PixelKey k = d.pixel;
        return plain(k) && k.blend && k.a == 0 && k.b == 1 && k.c != 1 && k.d == 1 && !k.function && !k.fog && !k.write_a && !d.covers && !d.depth_write && (d.depth == Depth::Always || (flat && d.depth == Depth::GreaterEqual)) && !d.view && !d.from_target && (!k.texture || d.palette);
    }
    const std::uint32_t *twin(const std::uint32_t *of, std::uint32_t colors) {
        Twin *oldest = &twins_[0];
        for (Twin &t : twins_) {
            if (t.of == of) return t.last = turn_, t.to;
            if (!oldest->of) continue;
            if (!t.of || turn_ - t.last > turn_ - oldest->last) oldest = &t;
        }
        std::uint32_t made[256];
        for (std::uint32_t n = 0; n < colors; ++n) made[n] = along(of[n], 255.0f);
        std::uint32_t *const to = to_.palette(colors, made);
        if (!to) return nullptr;
        if (oldest->of) to_.free_palette(oldest->to, oldest->colors);
        *oldest = {of, to, colors, turn_};
        return to;
    }
    static constexpr std::uint32_t kRepainted = 1024;
    template <class Paint> bool repaint(const Draw &d, const Paint &paint, std::uint32_t &corners, std::uint32_t &first_vertex, std::uint32_t &first_index) {
        const GpuVertex *const from = (d.stream ? stream_.vertices : vertices_) + d.first_vertex;
        const std::uint16_t *const which = (d.stream ? stream_.indices : indices_) + d.first_index;
        std::uint32_t low = 0xFFFF, high = 0;
        for (std::uint32_t c = 0; c < d.indices; ++c) low = std::min<std::uint32_t>(low, which[c]), high = std::max<std::uint32_t>(high, which[c]);
        if ((corners += high - low + 1) > kRepainted) return false;
        GpuVertex *const to = to_.vertices(high - low + 1, first_vertex);
        std::uint16_t *const i = to ? to_.indices(d.indices, first_index) : nullptr;
        if (!i) return false;
        std::uint32_t was = 0, is = 0;
        for (std::uint32_t c = 0; c <= high - low; ++c) {
            GpuVertex v = from[low + c];
            std::uint32_t rgba;
            std::memcpy(&rgba, &v.r, 4);
            if (!c || rgba != was) was = rgba, is = paint(rgba);
            std::memcpy(&v.r, &is, 4);
            to[c] = v;
        }
        for (std::uint32_t c = 0; c < d.indices; ++c) i[c] = static_cast<std::uint16_t>(which[c] - low);
        return true;
    }
    bool take_along(Draw *const *clouds, unsigned many) {
        struct { std::uint32_t vertex, index; const std::uint32_t *palette; } now[kClouds];
        std::uint32_t corners = 0;
        for (unsigned n = 0; n < many; ++n) {
            const Draw &d = *clouds[n];
            now[n].palette = d.palette;
            if (d.pixel.texture) {
                const std::uint32_t colors = colors_of(d.texture);
                if (!colors || !(now[n].palette = twin(d.palette, colors))) return false;
            }
            const float one = d.pixel.texture ? 128.0f : 255.0f;
            if (!repaint(d, [one](std::uint32_t rgba) { return along(rgba, one); }, corners, now[n].vertex, now[n].index)) return false;
        }
        for (unsigned n = 0; n < many; ++n) {
            Draw &d = *clouds[n];
            d.first_vertex = now[n].vertex, d.first_index = now[n].index, d.palette = now[n].palette;
            d.stream = false;
        }
        return true;
    }

    static bool copies(const Draw &d) {
        const PixelKey k = d.pixel;
        return d.indices && d.covers && d.from_target && !d.view && k.texture && !k.function && !k.blend && k.straight && !k.clamp && !k.fog && !k.alpha_test && !k.date && !k.scissor && !k.lines && !k.own && !k.tone && !k.alpha_bits &&
               !k.set_alpha && !k.special && k.write_rgb && !k.write_a && d.linear && d.depth == Depth::Always && !d.depth_write;
    }
    bool half_over(const Draw &a, const Draw &b, float *by) const {
        const PixelKey o = b.pixel;
        if (!b.covers || a.texture != b.texture || a.indices != b.indices || b.view || a.stream != b.stream || !b.linear || b.depth != Depth::Always || b.depth_write) return false;
        if (!o.texture || o.function || !o.blend || o.a != 0 || o.b != 1 || o.c != 2 || o.d != 1 || !near(b.fix, 0.5f, 0.001f) || !o.straight || o.clamp || o.fog || o.alpha_test || o.date || o.scissor || o.lines || o.own || o.tone || o.alpha_bits ||
            o.set_alpha || o.special || !o.write_rgb || o.write_a)
            return false;
        const GpuVertex *const v = a.stream ? stream_.vertices : vertices_;
        const std::uint16_t *const i = a.stream ? stream_.indices : indices_;
        std::uint32_t colour = 0;
        bool same = v && i;
        for (std::uint32_t c = 0; c < a.indices && same; ++c) {
            const GpuVertex &p = v[a.first_vertex + i[a.first_index + c]], &q = v[b.first_vertex + i[b.first_index + c]];
            std::uint32_t paint[2];
            std::memcpy(&paint[0], &p.r, 4), std::memcpy(&paint[1], &q.r, 4);
            const float s = q.s * b.texture_scale[0] - p.s * a.texture_scale[0], t = q.t * b.texture_scale[1] - p.t * a.texture_scale[1];
            if (!c) by[0] = s, by[1] = t, colour = paint[0];
            same = p.x == q.x && p.y == q.y && paint[0] == colour && paint[1] == colour && near(s, by[0], 1e-5f) && near(t, by[1], 1e-5f);
        }
        by[0] += b.texture_offset[0] - a.texture_offset[0], by[1] += b.texture_offset[1] - a.texture_offset[1];
        return same;
    }
    void join_passes(List &l) {
        bool flat = !l.depth || !depth_use(l.depth).written;
        for (const Draw &d : l.draws) flat &= !d.indices || !d.depth_write;
        for (std::size_t n = 0; n + 1 < l.draws.size(); ++n) {
            Draw &a = l.draws[n];
            if (!copies(a)) continue;
            float by[2] = {};
            const bool twice = half_over(a, l.draws[n + 1], by), curve = curved_ && !exact();
            if (twice) {
                a.pixel.special = 1, a.pixel.function = 1;
                a.clamp[0] = by[0], a.clamp[1] = by[1], a.clamp[2] = a.clamp[3] = 0;
                l.draws[n + 1].indices = 0;
                ++g_planned.joined;
            } else if (!curve) continue;
            Draw *clouds[kClouds];
            unsigned many = 0;
            for (std::size_t m = n + (twice ? 2 : 1); m < l.draws.size(); ++m) {
                Draw &c = l.draws[m];
                if (!c.indices) continue;
                const PixelKey p = c.pixel;
                if (p.tone && !p.special && c.covers) {
                    if (many && !(curve && take_along(clouds, many))) break;
                    a.pixel.special = a.pixel.tone = 1;
                    c.indices = 0;
                    ++g_planned.joined;
                    if (curve) {
                        a.pixel.function = 0;
                        a.texture_offset[0] += by[0] * 0.5f, a.texture_offset[1] += by[1] * 0.5f;
                    }
                    break;
                }
                if (curve && many < kClouds && cloud(c, flat)) clouds[many++] = &c;
                else if (!plain(p) || !p.blend || p.a != 0 || p.b != 2 || p.c == 1 || p.d != 1 || p.write_a || c.covers || c.depth_write) break;
            }
        }
    }

    void sink(int k, std::uint64_t which) {
        List &l = lists_[k];
        if (l.version >= 0 || l.from.empty() || !l.depth) return;
        const DepthUse &use = depth_use(l.depth);
        if (!use.like || use.like_turn != turn_) return;
        int world = -1;
        each(which & ~bit(k), [&](int n) { if (lists_[n].version < 0 && lists_[n].depth == use.like) world = n; });
        if (world < 0) return;
        const Size *size = nullptr;
        for (const Size &s : sizes_)
            if (s.handle == lists_[world].color) size = &s;
        std::size_t n = 0;
        while (n < l.draws.size() && !(copies(l.draws[n]) && l.draws[n].texture == lists_[world].color)) ++n;
        Map m;
        std::uint32_t light = 0;
        if (!size || n == l.draws.size() || !map_of(l.draws[n], m, &light) || (light & 0xFFu) < 64 || (light >> 8 & 0xFFu) < 64 || (light >> 16 & 0xFFu) < 64) return;
        const float wide = static_cast<float>(size->width), high = static_cast<float>(size->height);
        std::uint32_t part[3];
        for (unsigned c = 0; c < 3; ++c) part[c] = (128u << 16) / (light >> c * 8 & 0xFFu);
        const auto paint = [&part](std::uint32_t rgba) {
            const auto of = [&](unsigned c) { return std::min(255u, ((rgba >> c * 8 & 0xFFu) * part[c] + 0x8000u) >> 16) << c * 8; };
            return (rgba & 0xFF000000u) | of(0) | of(1) | of(2);
        };
        for (++n; n < l.draws.size(); ++n) {
            Draw &c = l.draws[n];
            if (!c.indices) continue;
            const PixelKey p = c.pixel;
            if (p.tone || c.depth_write || (!p.blend && p.write_rgb)) break;
            if (c.depth == Depth::Always || c.view || c.from_target || !p.blend || p.write_a || p.date || p.own || p.alpha_bits || p.special || p.lines || p.scissor || (p.texture && p.function)) continue;
            std::uint32_t corners = 0, vertex = 0, index = 0;
            if (!repaint(c, paint, corners, vertex, index)) continue;
            Draw &to = lists_[world].draws.emplace_back(c);
            to.first_vertex = vertex, to.first_index = index, to.stream = false;
            to.scale[0] = wide * m.across[0] * c.scale[0], to.offset[0] = wide * (m.at[0] + m.across[0] * (c.offset[0] + 0.5f)) - 0.5f;
            to.scale[1] = high * m.down[1] * c.scale[1], to.offset[1] = high * (m.at[1] + m.down[1] * (c.offset[1] + 0.5f)) - 0.5f;
            to.covers = false;
            c.indices = 0;
            ++g_planned.sunk;
        }
    }

    static bool plain(const PixelKey k) { return !k.alpha_test && !k.date && !k.lines && !k.scissor && !k.alpha_bits && !k.set_alpha && !k.tone && !k.own && !k.special; }
    static bool reads_alpha(const PixelKey k) { return k.date || k.own || k.alpha_bits || (k.tone && !k.special) || (k.blend && k.c == 1 && !k.opaque_target) || k.shine(); }
    static int only_alpha(const Draw &d) {
        const PixelKey k = d.pixel;
        return d.covers && plain(k) && !k.write_rgb && k.write_a && !k.texture && d.depth == Depth::Always && d.alpha_least == d.alpha_most ? d.alpha_most : -1;
    }
    template <class F> bool each_corner(const Draw &d, const F &f) const {
        const GpuVertex *const v = d.stream ? stream_.vertices : vertices_;
        const std::uint16_t *const i = d.stream ? stream_.indices : indices_;
        if (d.view || !v || !i) return false;
        for (std::uint32_t n = 0; n < d.indices; ++n)
            if (!f(v[d.first_vertex + i[d.first_index + n]])) return false;
        return true;
    }
    static constexpr float kNearer = 1.0f / (1u << 24);
    bool farthest(const Draw &d) const {
        if (d.depth != Depth::GreaterEqual && d.depth != Depth::Greater) return false;
        if (!d.view) return !each_corner(d, [&](const GpuVertex &v) { return v.z * d.scale[2] + d.offset[2] > kNearer * 0.75f; });
        const View &v = *d.view;
        const float *const x = v.matrix[0], *const y = v.matrix[1], *const z = v.matrix[2], *const o = v.matrix[3];
        const float ww = x[3] * x[3] + y[3] * y[3] + z[3] * z[3];
        if (!(ww > 0)) return true;
        const float a = (x[2] * x[3] + y[2] * y[3] + z[2] * z[3]) / ww, b = o[2] - a * o[3];
        return !(b * v.scale[2] > 0 && std::abs(b) > 0.05f);
    }
    bool looks_straight(const Draw &d, float (&at)[4], std::uint32_t &paint) const {
        float first[4] = {}, far[2] = {};
        bool begun = false;
        paint = 0;
        const auto place = [&](const GpuVertex &g, float (&to)[4]) {
            if (g.q == 0) return false;
            to[0] = static_cast<float>(g.x) * d.scale[0] + d.offset[0] + 0.5f, to[1] = static_cast<float>(g.y) * d.scale[1] + d.offset[1] + 0.5f;
            to[2] = g.s / g.q * d.texture_scale[0] + d.texture_offset[0], to[3] = g.t / g.q * d.texture_scale[1] + d.texture_offset[1];
            return true;
        };
        if (!each_corner(d, [&](const GpuVertex &g) {
                float p[4];
                if (!place(g, p)) return false;
                std::uint32_t color;
                std::memcpy(&color, &g.r, 4);
                if (!std::exchange(begun, true)) std::memcpy(first, p, sizeof p), paint = color;
                for (int n = 0; n < 2; ++n)
                    if (std::abs(p[n] - first[n]) > std::abs(far[n])) far[n] = p[n] - first[n], at[n] = (p[2 + n] - first[2 + n]) / far[n];
                return color == paint;
            }) || std::abs(far[0]) < 8 || std::abs(far[1]) < 8) return false;
        for (int n = 0; n < 2; ++n) at[2 + n] = first[2 + n] - first[n] * at[n];
        return each_corner(d, [&](const GpuVertex &g) {
            float p[4];
            place(g, p);
            return near(p[0] * at[0] + at[2], p[2], 0.004f) && near(p[1] * at[1] + at[3], p[3], 0.004f);
        });
    }

    static constexpr Handle kAsked = 0xBFFFFFFFu;
    static bool marks(const Draw &d) { return d.pixel.bits == 0x00100000u && d.indices == 6 && !d.view && !d.stream && !d.covers && !d.depth_write; }
    bool square_of(const Draw &d, Square &s) const {
        s = {1e9f, 1e9f, -1e9f, -1e9f, 0};
        return each_corner(d, [&](const GpuVertex &v) {
            const float x = static_cast<float>(v.x) * d.scale[0] + d.offset[0] + 0.5f, y = static_cast<float>(v.y) * d.scale[1] + d.offset[1] + 0.5f;
            s.x0 = std::min(s.x0, x), s.y0 = std::min(s.y0, y), s.x1 = std::max(s.x1, x), s.y1 = std::max(s.y1, y), s.z = v.z * d.scale[2] + d.offset[2];
            return true;
        }) && s.x1 - s.x0 <= 64 && s.y1 - s.y0 <= 64;
    }
    bool aim(Draw &d, const Square &s) {
        GpuVertex *const v = vertices_ ? vertices_ + d.first_vertex : nullptr;
        if (!v) return false;
        for (int c = 0; c < 4; ++c) v[c].s = s.u + (s.x1 - s.x0) * 0.5f * s.across, v[c].t = s.v + (s.y1 - s.y0) * 0.5f * s.down;
        const float x = std::max((s.x1 - s.x0) * 0.25f - 0.5f, 0.0f) * s.across, y = std::max((s.y1 - s.y0) * 0.25f - 0.5f, 0.0f) * s.down;
        if (!board_ || board_by_[0] != x || board_by_[1] != y || board_by_[2] != s.strength) {
            auto &to = boards_[boards_used_++ % std::size(boards_)];
            unsigned n = 0;
            for (int j = 0; j < 5; ++j)
                for (int i = j & 1; i < 5; i += 2, ++n) to[n][0] = static_cast<float>(i - 2) * x, to[n][1] = static_cast<float>(j - 2) * y, to[n][2] = s.strength / 13, to[n][3] = 0;
            board_ = to, board_by_[0] = x, board_by_[1] = y, board_by_[2] = s.strength;
        }
        d.places = board_;
        return true;
    }
    bool make_way(Square &s, List &l) {
        for (Square &o : l.squares) {
            const float w = std::min(s.x1, o.x1) - std::max(s.x0, o.x0), h = std::min(s.y1, o.y1) - std::max(s.y0, o.y0), wide = o.x1 - o.x0, high = o.y1 - o.y0;
            if (w <= 0 || h <= 0 || w * h < 0.05f * wide * high || std::abs(s.z - o.z) < 0.12f * std::max(s.z, o.z)) continue;
            Square mine = s, its = o;
            float best = 0;
            const auto size = [](const Square &q) {
                const float a = q.x1 - q.x0, b = q.y1 - q.y0;
                return a < 1.5f || b < 1.5f ? 0.0f : a * b;
            };
            for (int way = 0; way < 4; ++way)
                for (const float part : {0.0f, 0.5f, 1.0f}) {
                    Square a = s, b = o;
                    const float x = std::floor(std::max(s.x0, o.x0) + w * part + 0.5f), y = std::floor(std::max(s.y0, o.y0) + h * part + 0.5f);
                    if (way == 0) a.x1 = std::min(a.x1, x), b.x0 = std::max(b.x0, x);
                    else if (way == 1) b.x1 = std::min(b.x1, x), a.x0 = std::max(a.x0, x);
                    else if (way == 2) a.y1 = std::min(a.y1, y), b.y0 = std::max(b.y0, y);
                    else b.y1 = std::min(b.y1, y), a.y0 = std::max(a.y0, y);
                    if (const float least = std::min(size(a), size(b)); least > best) best = least, mine = a, its = b;
                }
            if (best < 10 || o.draw >= l.draws.size()) {
                TRACE("[plan]   a square at %.0f %.0f, %g near, over one at %.0f %.0f, %g near: %.0f of %.0f pixels\n", static_cast<double>(s.x0), static_cast<double>(s.y0), static_cast<double>(s.z), static_cast<double>(o.x0), static_cast<double>(o.y0), static_cast<double>(o.z), static_cast<double>(w * h), static_cast<double>(wide * high));
                return false;
            }
            its.u += (its.x0 - o.x0) * o.across, its.v += (its.y0 - o.y0) * o.down;
            const bool moved = its.x0 != o.x0 || its.x1 != o.x1 || its.y0 != o.y0 || its.y1 != o.y1;
            o = its, s = mine;
            if (moved && !aim(l.draws[o.draw], o)) return false;
        }
        return true;
    }
    bool narrow(Draw &d) {
        Square q;
        if (!square_of(d, q)) return false;
        std::uint32_t first_vertex = 0, first_index = 0;
        const GpuVertex like = vertices_[d.first_vertex + indices_[d.first_index]];
        q.x0 = std::max(q.x0, own_part_.x0), q.y0 = std::max(q.y0, own_part_.y0), q.x1 = std::min(q.x1, own_part_.x1), q.y1 = std::min(q.y1, own_part_.y1);
        GpuVertex *const v = vertices(4, first_vertex);
        std::uint16_t *const i = v ? indices(6, first_index) : nullptr;
        if (!i || q.x1 <= q.x0 || q.y1 <= q.y0) return false;
        for (int c = 0; c < 4; ++c) {
            v[c] = like;
            v[c].x = static_cast<std::uint16_t>((c & 1 ? q.x1 : q.x0) * 16 + 0.5f), v[c].y = static_cast<std::uint16_t>((c & 2 ? q.y1 : q.y0) * 16 + 0.5f);
        }
        static const std::uint16_t order[6] = {0, 1, 2, 2, 1, 3};
        std::memcpy(i, order, sizeof order);
        d.scale[0] = d.scale[1] = 1.0f / 16.0f, d.offset[0] = d.offset[1] = -0.5f;
        d.first_vertex = first_vertex, d.first_index = first_index;
        return true;
    }
    bool glimpse(const Draw &d) {
        Glimpse &g = glimpse_;
        const PixelKey k = d.pixel;
        const auto only = [k] {
            PixelKey o = k;
            o.clamp = o.scissor = 0;
            return o.bits == 0x10100009u;
        };
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (static const bool never = std::getenv("PS2_NO_GLIMPSE"); never) return false;
#endif
        if (d.depth != Depth::Always || d.depth_write || d.stream || d.view) return false;
        if (!g.stage || (bound_ == g.small && g.stage != 2)) {
            if (!(bound_ & kSmall) || (d.texture & (kSmall | kVersion)) || !d.texture || d.indices != 6 || !only()) return false;
            Map m;
            if (!map_of(d, m) || !near(m.left, 0, 0.1f) || !near(m.top, 0, 0.1f) || m.right > 64.1f || m.bottom > 64.1f || m.across[0] <= 0 || m.down[1] <= 0 || !near(m.across[1], 0, 1e-6f) || !near(m.down[0], 0, 1e-6f)) return false;
            if (!near(texels(d, 0) * m.across[0], 1, 0.01f)) return false;
            Square here;
            if (!square_of(d, here)) return false;
            release();
            g.stage = 1, g.small = bound_, g.depth = depth_, g.large = d.texture, g.copy = d, g.map = m, g.z = here.z;
            return true;
        }
        if (g.stage == 2) {
            if (bound_ != g.small || d.texture != kAsked || d.indices < 6 || !only()) return false;
            const GpuVertex *const v = vertices_ + d.first_vertex;
            const std::uint16_t *const i = indices_ + d.first_index;
            float wide = 0, high = 0;
            for (int n = 0; n < 6; ++n) wide = std::max(wide, v[i[n]].s * d.texture_scale[0] * static_cast<float>(small_[g.small & ~kSmall].width)), high = std::max(high, v[i[n]].t * d.texture_scale[1] * static_cast<float>(small_[g.small & ~kSmall].height));
            if (wide < 2 || high < 2 || wide > g.map.right + 0.1f || high > g.map.bottom + 0.1f) return false;
            g.stage = 3, g.reduce = d, g.wide = wide, g.high = high;
            return true;
        }
        if (g.stage != 3 || !(bound_ & kSmall) || bound_ == g.small || d.texture != g.small || d.indices != 6 || (k.bits & ~0x00400010u) != 0x10191109u) return false;
        Square to;
        if (!square_of(d, to) || !near(to.x1 - to.x0, 1, 0.01f) || !near(to.y1 - to.y0, 1, 0.01f)) return false;
        const GpuVertex &corner = vertices_[d.first_vertex + indices_[d.first_index]];
        if (corner.s * d.texture_scale[0] > 1.0f / 64 || corner.t * d.texture_scale[1] > 1.0f / 64) return false;
        const Handle large = g.large;
        Square from{g.map.at[0] / g.map.across[0], g.map.at[1] / g.map.down[1], 0, 0, g.z, g.map.at[0], g.map.at[1], g.map.across[0], g.map.down[1], 0};
        from.x1 = from.x0 + g.wide, from.y1 = from.y0 + g.high;
        from.strength = static_cast<float>(corner.r) / 64.0f;
        if (own_part_.draw) {
            const float x = std::max(from.x0, own_part_.x0), y = std::max(from.y0, own_part_.y0);
            from.u += (x - from.x0) * from.across, from.v += (y - from.y0) * from.down;
            from.x0 = x, from.y0 = y, from.x1 = std::min(from.x1, own_part_.x1), from.y1 = std::min(from.y1, own_part_.y1);
            if (from.x1 - from.x0 < 1 || from.y1 - from.y0 < 1) return false;
        }
        Draw m;
        GpuVertex *const v = vertices(4, m.first_vertex);
        std::uint16_t *const i = v ? indices(6, m.first_index) : nullptr;
        if (!i) return false;
        for (int c = 0; c < 4; ++c) v[c] = GpuVertex{static_cast<std::uint16_t>(((c & 1) ? to.x1 : to.x0) * 16 + 0.5f), static_cast<std::uint16_t>(((c & 2) ? to.y1 : to.y0) * 16 + 0.5f), 0.0f, 128, 128, 128, 128, 0.0f, 0.0f, 1.0f, 0, {}};
        static const std::uint16_t order[6] = {0, 1, 2, 2, 1, 3};
        std::memcpy(i, order, sizeof order);
        m.pixel.texture = m.pixel.texture_alpha = m.pixel.write_rgb = m.pixel.write_a = m.pixel.set_alpha = m.pixel.straight = m.pixel.special = 1;
        m.pixel.function = 3, m.pixel.a = 13 & 3, m.pixel.b = 13 >> 2;
        m.texture = large;
        m.from_target = m.linear = m.edge[0] = m.edge[1] = true;
        m.scale[0] = m.scale[1] = 1.0f / 16.0f, m.offset[0] = m.offset[1] = -0.5f;
        m.texture_scale[0] = m.texture_scale[1] = 1.0f;
        m.indices = 6;
        if (!aim(m, from)) return false;
        g.stage = 0;
        draw(m);
        if (list_ >= 0) {
            List &l = lists_[list_];
            if (l.squares.empty() && l.from.size() == 1 && l.from[0] == large) l.squares_of = squares_on_ = large;
            from.draw = static_cast<std::uint16_t>(l.draws.size() - 1);
            l.squares.push_back(from);
        }
        ++g_planned.glimpses, ++asking_;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (static const bool tell = std::getenv("PS2_SQUARES"); tell)
            std::fprintf(stderr, "[square] %llu: %.1f %.1f to %.1f %.1f, %g near, into %.0f %.0f; %08llX colour %u %u %u %u\n", static_cast<unsigned long long>(frame_count()), static_cast<double>(from.x0), static_cast<double>(from.y0), static_cast<double>(from.x1), static_cast<double>(from.y1), static_cast<double>(from.z), static_cast<double>(to.x0), static_cast<double>(to.y0), static_cast<unsigned long long>(k.bits), corner.r, corner.g, corner.b, corner.a);
#endif
        return true;
    }
    void release() {
        if (!glimpse_.stage) return;
        const Glimpse g = glimpse_;
        glimpse_.stage = 0;
        asked_ = 0;
        releasing_ = true;
        const Handle bound = bound_, depth = depth_;
        if (bound != g.small || depth != g.depth) bind(g.small, g.depth);
        draw(g.copy);
        if (g.stage >= 2) asked_ = renew(g.small);
        if (g.stage >= 3 && asked_) {
            Draw d = g.reduce;
            d.texture = asked_;
            draw(d);
        }
        if (bound != g.small || depth != g.depth) bind(bound, depth);
        releasing_ = false;
    }

    struct Place { float x, y, share; };
    const float (*keep_places(const Place *from, unsigned count, float width, float height))[4] {
        auto &to = places_[places_used_++ % std::size(places_)];
        for (unsigned n = 0; n < count; ++n) to[n][0] = from[n].x / width, to[n][1] = from[n].y / height, to[n][2] = from[n].share, to[n][3] = 0;
        return to;
    }
    static unsigned in_pairs(Place *p, unsigned count) {
        bool row = true, column = true;
        for (unsigned n = 1; n < count; ++n) row &= near(p[n].y, p[0].y, 0.01f), column &= near(p[n].x, p[0].x, 0.01f);
        if (count < 2 || (!row && !column)) return count;
        const auto at = [row](const Place &q) { return row ? q.x : q.y; };
        std::sort(p, p + count, [&](const Place &a, const Place &b) { return at(a) < at(b); });
        unsigned made = 0;
        for (unsigned n = 0; n < count; ++n) {
            Place q = p[n];
            if (n + 1 < count && near(at(p[n + 1]) - at(q), 1, 0.01f) && q.share > 0 && p[n + 1].share > 0) {
                const float all = q.share + p[n + 1].share, part = p[n + 1].share / all;
                (row ? q.x : q.y) += part;
                q.share = all;
                ++n;
            }
            p[made++] = q;
        }
        return made;
    }
    bool same_place(const Draw &a, const Draw &b) const { return !std::memcmp(a.scissor, b.scissor, sizeof a.scissor) && !std::memcmp(a.clamp, b.clamp, sizeof a.clamp); }
    static float texels(const Draw &d, int way) { return d.texture_scale[way] > 0 && d.texture_scale[way] < 1.0f / 64 ? 1.0f / (16 * d.texture_scale[way]) : 0; }

    void soften(List &l) {
        for (std::size_t n = 0; n + 2 < l.draws.size(); ++n) {
            Draw &first = l.draws[n];
            if (!first.indices || !first.from_target || first.view || first.indices != 6) continue;
            simplify_blending(first);
            const auto fits = [](PixelKey k) {
                k.clamp = k.scissor = 0;
                return plain(k) && k.texture && !k.function && k.straight && !k.fog && k.write_rgb;
            };
            const float width = texels(first, 0), height = texels(first, 1);
            Map at;
            if (!fits(first.pixel) || first.pixel.blend || !first.linear || first.depth != Depth::Always || first.depth_write || !width || !height || !map_of(first, at)) continue;
            Place places[15] = {{0, 0, 1}};
            unsigned count = 1;
            std::size_t last = n;
            for (std::size_t m = n + 1; m < l.draws.size() && count < 15; ++m) {
                const Draw &d = l.draws[m];
                const PixelKey k = d.pixel;
                Map to;
                if (!d.indices || d.texture != first.texture || d.view || d.indices != 6 || !fits(k) || !k.blend || k.a != 0 || k.b != 1 || k.c != 2 || k.d != 1 || d.fix < 0 || d.fix > 1 || k.clamp != first.pixel.clamp || k.scissor != first.pixel.scissor || k.write_a != first.pixel.write_a || !d.linear || !same_place(d, first) ||
                    d.depth != Depth::Always || d.depth_write || !map_of(d, to) || !near(to.across[0], at.across[0], 1e-5f) || !near(to.down[1], at.down[1], 1e-5f) || !near(to.across[1], at.across[1], 1e-5f) || !near(to.down[0], at.down[0], 1e-5f) ||
                    !near(to.left, at.left, 4.1f) || !near(to.right, at.right, 4.1f) || !near(to.top, at.top, 4.1f) || !near(to.bottom, at.bottom, 4.1f))
                    break;
                for (unsigned p = 0; p < count; ++p) places[p].share *= 1 - d.fix;
                places[count++] = {(to.at[0] - at.at[0]) * width, (to.at[1] - at.at[1]) * height, d.fix};
                last = m;
            }
            if (count < 3) continue;
            const float u = (at.at[0] + at.across[0] * 0.5f) * width, v = (at.at[1] + at.down[1] * 0.5f) * height;
            if (near(at.across[0] * width, 1, 0.001f) && near(at.down[1] * height, 1, 0.001f) && near(u - std::floor(u), 0.5f, 0.01f) && near(v - std::floor(v), 0.5f, 0.01f)) count = in_pairs(places, count);
            first.pixel.special = 1, first.pixel.function = 3, first.pixel.a = count & 3u, first.pixel.b = count >> 2, first.pixel.c = first.pixel.d = 0;
            first.places = keep_places(places, count, width, height);
            for (std::size_t m = n + 1; m <= last; ++m) l.draws[m].indices = 0;
            ++g_planned.softened;
            n = last;
        }
    }

    bool one_step(const List &l, float (&by)[2], int &from) const {
        if (l.version < 0 || l.draws.size() != 1) return false;
        const Draw &d = l.draws[0];
        PixelKey k = d.pixel;
        k.clamp = k.scissor = 0;
        if (!d.indices || !(d.texture & kVersion) || !d.from_target || !plain(k) || !k.texture || !k.texture_alpha || k.function || k.blend || !k.straight || k.fog || !k.write_rgb || !k.write_a || !d.linear || d.depth != Depth::Always || d.depth_write) return false;
        from = static_cast<int>(d.texture & ~kVersion);
        const Small &s = small_[versions_[from].target & ~kSmall];
        float at[4];
        std::uint32_t paint;
        if (!looks_straight(d, at, paint) || paint != 0x80808080u) return false;
        const float size[2] = {static_cast<float>(s.width), static_cast<float>(s.height)};
        for (int n = 0; n < 2; ++n) {
            if (!near(at[n] * size[n], 1, 0.002f)) return false;
            by[n] = at[2 + n] * size[n];
            if (by[n] < -0.01f || by[n] > 1.01f) return false;
        }
        return true;
    }
    void soften(int k) {
        List &l = lists_[k];
        float by[2];
        int from = -1;
        if (!one_step(l, by, from)) return;
        const float own[2] = {by[0], by[1]};
        float share[2][8] = {{1}, {1}};
        int steps = 0, source = -1;
        const auto add = [&] {
            for (int n = 0; n < 2; ++n)
                for (int c = 7; c >= 0; --c) share[n][c] = share[n][c] * (1 - by[n]) + (c ? share[n][c - 1] * by[n] : 0);
            ++steps, source = from;
        };
        add();
        for (int at = k; steps < 5;) {
            const int before = versions_[source].list;
            if (before < 0 || before == at || !one_step(lists_[before], by, from) || !same_place(lists_[before].draws[0], l.draws[0]) || lists_[before].draws[0].pixel.bits != l.draws[0].pixel.bits) break;
            add();
            at = before;
        }
        if (steps < 2) return;
        Place line[2][8], places[15];
        unsigned count[2], all = 0;
        for (int n = 0; n < 2; ++n) {
            count[n] = 0;
            for (int c = 0; c < 8; ++c)
                if (share[n][c] > 0.002f) line[n][count[n]++] = Place{static_cast<float>(c), 0, share[n][c]};
            count[n] = in_pairs(line[n], count[n]);
        }
        if (count[0] * count[1] > 15) return;
        for (unsigned y = 0; y < count[1]; ++y)
            for (unsigned x = 0; x < count[0]; ++x) places[all++] = {line[0][x].x - own[0], line[1][y].x - own[1], line[0][x].share * line[1][y].share};
        Draw &d = l.draws[0];
        const int old = static_cast<int>(d.texture & ~kVersion);
        const Small &s = small_[versions_[source].target & ~kSmall];
        d.texture = kVersion | static_cast<Handle>(source);
        d.pixel.special = 1, d.pixel.function = 3, d.pixel.a = all & 3u, d.pixel.b = all >> 2;
        d.places = keep_places(places, all, static_cast<float>(s.width), static_cast<float>(s.height));
        std::erase(l.versions, old);
        --versions_[old].lookers;
        l.versions.push_back(source);
        ++versions_[source].lookers;
        l.before = 0;
        if (const int first = versions_[source].list; first >= 0) l.before = lists_[first].before | bit(first);
        TRACE("[plan]   %d steps of softening are one look at %u places\n", steps, all);
        ++g_planned.softened;
    }
    void soften_all(std::uint64_t which) {
        int some[kLists], count = 0;
        each(which, [&](int k) {
            List &l = lists_[k];
            if (l.version >= 0 && l.draws.size() == 1 && l.draws[0].from_target) some[count++] = k;
            else if (l.version < 0 && l.draws.size() >= 3 && l.draws.size() < 16 && !l.from.empty()) soften(l);
        });
        std::sort(some, some + count, [this](int a, int b) { return lists_[a].serial > lists_[b].serial; });
        for (int n = 0; n < count; ++n) soften(some[n]);
    }

    static bool gleams_on(const Draw &d) {
        const PixelKey k = d.pixel;
        return d.indices && d.view && (d.view->look == Look::Gleam || reflects(d.view->look)) && plain(k) && k.blend && k.a == 0 && k.b == 2 && k.c == 1 && k.d == 1 && d.depth == Depth::GreaterEqual && !d.depth_write;
    }
    static bool on_solid(const std::vector<Draw> &all, std::size_t from, std::size_t to) {
        const auto like = [](const Draw &under, const Draw &d) {
            const std::uint32_t less = std::min(d.indices, under.indices), more = std::max(d.indices, under.indices);
            const Range a = alpha_of(under);
            return under.indices && under.view && plain(under.pixel) && !under.pixel.blend && under.pixel.write_a && under.depth_write && more - less <= 12 && a.least == 128 && a.most == 128;
        };
        std::size_t u = from;
        for (std::size_t n = to; n-- > from;) {
            const Draw &d = all[n];
            bool found = false;
            for (int tries = 0; tries < 8 && u > 0 && !found; ++tries) {
                const Draw &under = all[--u];
                if (under.covers) return false;
                found = like(under, d);
                if (!found && under.indices && under.pixel.write_a && !under.depth_write) return false;
            }
            if (!found) return false;
        }
        return true;
    }
    bool only_its_bit(const std::vector<Draw> &all, std::size_t at) const {
        for (std::size_t n = at + 1; n < all.size(); ++n) {
            const Draw &d = all[n];
            if (!d.indices) continue;
            if (only_alpha(d) >= 0) break;
            if (d.pixel.own || d.pixel.alpha_bits || d.pixel.shine()) {
                TRACE("[plan]   after %zu: %zu, %08X, asks for alpha\n", at, n, d.pixel.bits);
                return false;
            }
            if (gleams_on(d)) {
                std::size_t last = n + 1;
                while (last < all.size() && gleams_on(all[last])) ++last;
                if (!on_solid(all, n, last)) {
                    TRACE("[plan]   after %zu: gleams %zu to %zu, not on anything solid\n", at, n, last);
                    return false;
                }
                n = last - 1;
            } else if (d.pixel.blend && d.pixel.c == 1 && !d.pixel.opaque_target && d.pixel.date != 1) {
                TRACE("[plan]   after %zu: %zu, %08X, asks for alpha\n", at, n, d.pixel.bits);
                return false;
            }
        }
        return true;
    }

    void fold(List &l) {
        std::vector<Draw> &all = l.draws;
        const auto leave_out = [](Draw &d) { d.indices = 0, ++g_planned.folded; };
        for (const std::uint16_t n : l.wide) faint(all[n]);
        for (Draw &d : all)
            if (d.indices && !simplify_test(d)) d.indices = 0, ++g_planned.left_out;
        for (std::size_t w = 1; w < l.wide.size(); ++w) {
            const std::size_t at = l.wide[w];
            Draw &mark = all[at];
            const Draw &clear = all[l.wide[w - 1]];
            if (!mark.indices || !mark.pixel.own || mark.pixel.write_rgb || mark.pixel.write_a || !mark.depth_write || mark.depth != Depth::Always || mark.pixel.date || mark.pixel.lines || mark.pixel.scissor) continue;
            if (l.wide[w - 1] + 1u != at || !clear.depth_write || clear.depth != Depth::Always || !plain(clear.pixel)) continue;
            if (!each_corner(clear, [&](const GpuVertex &v) { return v.z * clear.scale[2] + clear.offset[2] == 0.0f; }) || !each_corner(mark, [&](const GpuVertex &v) { return v.z * mark.scale[2] + mark.offset[2] <= kNearer * 1.25f; })) continue;
            bool matters = false;
            for (std::size_t n = at + 1; n < all.size() && !matters; ++n) {
                const Draw &d = all[n];
                if (!d.indices) continue;
                if (d.covers && d.depth_write && d.depth == Depth::Always && plain(d.pixel)) break;
                matters = farthest(d);
            }
            if (!matters) leave_out(mark);
        }
        for (std::size_t w = 1; w + 1 < l.wide.size(); ++w) {
            const std::size_t from = l.wide[w - 1], at = l.wide[w];
            Draw &shine = all[at];
            const PixelKey k = shine.pixel;
            if (!shine.indices || !shine.from_target || !plain(k) || !k.texture || k.function || !k.blend || k.a != 0 || k.b != 2 || k.c != 1 || k.d != 1 || k.opaque_target || !k.write_rgb || !k.straight || k.fog || shine.depth != Depth::Always || shine.depth_write) continue;
            if (l.wide[w + 1] != at + 1 || only_alpha(all[at + 1]) < 0 || only_alpha(all[from]) != 0) continue;
            float map[4];
            std::uint32_t paint;
            if (!looks_straight(shine, map, paint)) continue;
            bool good = true;
            for (std::size_t n = from + 1; n < at && good; ++n) {
                Draw &d = all[n];
                if (!d.indices) continue;
                const PixelKey o = d.pixel;
                good = plain(o) && !o.write_rgb && o.write_a && !o.blend && o.texture && o.texture_alpha && !o.function && !o.clamp && !d.depth_write && !d.from_target && alpha_of(d).most <= 128 && (d.view || o.straight);
            }
            if (!good) continue;
            for (std::size_t n = from + 1; n < at; ++n) {
                Draw &d = all[n];
                if (!d.indices) continue;
                PixelKey o;
                o.texture = o.texture_alpha = o.straight = o.special = o.blend = o.unit = o.write_rgb = o.write_a = 1;
                o.function = 2, o.b = 2, o.d = 1;
                d.pixel = o;
                d.other = shine.texture;
                std::memcpy(d.clamp, map, sizeof map);
                for (int c = 0; c < 3; ++c) d.fog[c] = static_cast<float>(paint >> (c * 8) & 255u) / 128.0f;
                const bool within = k.clamp;
                d.alpha_low = within ? shine.clamp[0] : 0, d.alpha_high = within ? shine.clamp[1] : 0, d.bits[0] = within ? shine.clamp[2] : 1, d.bits[1] = within ? shine.clamp[3] : 1;
            }
            std::reverse(all.begin() + static_cast<std::ptrdiff_t>(from) + 1, all.begin() + static_cast<std::ptrdiff_t>(at));
            all[from].pixel.unit = 1, all[from].alpha_least = all[from].alpha_most = 128;
            leave_out(shine);
        }
        for (std::size_t w = 1; w < l.wide.size(); ++w) {
            const std::size_t at = l.wide[w];
            if (!all[at].indices || only_alpha(all[at]) != 128 || all[at].depth_write) continue;
            std::size_t from = at, gleams[8][2];
            int groups = 0;
            bool begins = false, shines = false;
            while (from-- > 0) {
                Draw &d = all[from];
                if (!d.indices) continue;
                if (d.pixel.shine()) {
                    shines = true;
                    continue;
                }
                if (only_alpha(d) == 128) {
                    begins = true;
                    break;
                }
                if (gleams_on(d)) {
                    const std::size_t last = from + 1;
                    while (from > 0 && gleams_on(all[from - 1])) --from;
                    if (groups == 8 || !on_solid(all, from, last)) {
                        TRACE("[plan]   alpha at %zu stays: gleams %zu to %zu, not on anything solid\n", at, from, last);
                        break;
                    }
                    gleams[groups][0] = from, gleams[groups++][1] = last;
                    continue;
                }
                if (reads_alpha(d.pixel)) {
                    TRACE("[plan]   alpha at %zu stays: %zu, %08X, asks for it\n", at, from, d.pixel.bits);
                    break;
                }
                if (d.covers && d.depth == Depth::Always && plain(d.pixel) && d.pixel.write_rgb && d.pixel.write_a && !d.pixel.blend) {
                    begins = true;
                    break;
                }
            }
            if (!begins || (shines && !only_its_bit(all, at))) {
                if (begins) TRACE("[plan]   alpha at %zu stays: something asks for it after the shine\n", at);
                continue;
            }
            for (int g = 0; g < groups; ++g)
                for (std::size_t n = gleams[g][0]; n < gleams[g][1]; ++n) all[n].pixel.c = 2, all[n].fix = 1.0f;
            for (std::size_t n = from; n < at; ++n) {
                Draw &d = all[n];
                PixelKey &k = d.pixel;
                if (!d.indices || k.shine()) continue;
                if (!k.write_rgb) {
                    k.write_a = 0;
                    continue;
                }
                simplify_blending(d);
                if (k.blend) {
                    k.write_a = 0;
                    continue;
                }
                const Range a = alpha_of(d);
                k.write_a = 1;
                if (a.least != 128 || a.most != 128) k.unit = 1;
            }
            leave_out(all[at]);
        }
    }
    static void faint(Draw &d) {
        PixelKey &k = d.pixel;
        if (k.blend && k.a == 1 && k.b == 2 && k.c == 2 && k.d == 2 && d.fix > 0.985f && d.fix <= 1.0f) k.blend = k.a = k.b = k.c = k.d = 0, k.write_rgb = 0;
    }

    void smear_all(std::uint64_t &which) {
        int tall[kLists], count = 0;
        each(which, [&](int k) {
            if (const int n = lists_[k].version; n >= 0)
                if (is_tall(small_[versions_[n].target & ~kSmall])) tall[count++] = k;
        });
        std::sort(tall, tall + count, [this](int a, int b) { return lists_[a].serial > lists_[b].serial; });
        for (int n = 0; n < count; ++n)
            if (which & bit(tall[n])) smear(tall[n], which);
    }

    void hand_on(std::uint64_t which) {
        list_ = -1;
        each(which, [&](int k) { which |= lists_[k].before; });
        which &= waiting_;
        each(which, [&](int k) { sink(k, which); });
        smear_all(which);
        soften_all(which);
        while (which) {
            std::uint64_t ready = 0;
            each(which, [&](int k) { if (!(lists_[k].before & which)) ready |= bit(k); });
            int small[kLists], large[kLists], smalls = 0, larges = 0;
            each(ready, [&](int k) {
                List &l = lists_[k];
                if (l.version >= 0 && !versions_[l.version].current && !versions_[l.version].lookers && l.version != pinned_) {
                    ++g_planned.left_out;
                    if (Version &v = versions_[l.version]; v.kept) {
                        for (int &n : small_[v.target & ~kSmall].versions)
                            if (n == l.version) n = -1;
                        v.kept = false;
                    }
                    return;
                }
                if (l.again && l.version < 0 && !(who_looks(l.color) & ~bit(k))) return;
                if (std::uint32_t paint; l.version >= 0 && !versions_[l.version].lookers && only_wipes(l, paint)) {
                    ++g_planned.left_out;
                    Version &v = versions_[l.version];
                    if (v.room >= 0) vacate(v);
                    v.room = -1, v.here = 0, v.blank = paint;
                    return;
                }
                const bool one = l.version >= 0 && versions_[l.version].room < 0 && (!l.depth || l.own);
                (one ? small[smalls++] : large[larges++]) = k;
            });
            const auto older = [this](int a, int b) { return lists_[a].serial < lists_[b].serial; };
            std::sort(small, small + smalls, older), std::sort(large, large + larges, older);
            if (smalls) several(small, smalls);
            for (int n = 0; n < larges; ++n) single(large[n]);
            each(ready, [&](int k) { gone(k); });
            which &= ~ready;
        }
    }

    static std::uint32_t with_rest(std::uint32_t units) {
        for (const std::uint32_t rows : kTogether)
            if (units * kUnit <= rows) return rows / kUnit;
        return kUnits;
    }

    static std::uint64_t starts(std::uint64_t free, std::uint32_t units) {
        for (std::uint32_t have = 1; have < units;) {
            const std::uint32_t more = std::min(have, units - have);
            free &= free >> more, have += more;
        }
        return free;
    }
    static constexpr std::uint32_t kTall = 256 / kUnit;
    int arrange(const int *which, int count, int room, std::uint8_t *unit) const {
        std::uint64_t free = ~taken_[room];
        int fit = 0;
        for (int tall = 1; tall >= 0; --tall)
            for (int n = 0; n < count; ++n) {
                const std::uint32_t units = versions_[lists_[which[n]].version].units;
                if ((units == kTall) != (tall == 1)) continue;
                unit[n] = 255;
                std::uint64_t at = starts(free, units);
                if (!at) continue;
                if (!tall) {
                    std::uint64_t inside = starts(free, kTall);
                    for (std::uint32_t have = 1; have < kTall; have *= 2) inside |= inside << have;
                    if (const std::uint64_t left = starts(free & ~inside, units)) at = left;
                    else at = 1ull << (63 - __builtin_clzll(at));
                }
                unit[n] = static_cast<std::uint8_t>(__builtin_ctzll(at));
                free &= ~run(unit[n], units), ++fit;
            }
        return fit;
    }
    void several(const int *which, int count) {
        int left[kLists];
        std::copy(which, which + count, left);
        while (count) {
            std::uint8_t unit[kLists], best[kLists] = {};
            int room = -1, most = 0, spoils = 0;
            std::uint32_t height = 0;
            for (int r = 0; r < static_cast<int>(kRooms); ++r) {
                const int fit = arrange(left, count, r, unit);
                if (!fit) continue;
                std::uint64_t taken = taken_[r];
                std::uint32_t low = kUnits, high = 0;
                for (int n = 0; n < count; ++n) {
                    if (unit[n] == 255) continue;
                    const std::uint32_t units = versions_[lists_[left[n]].version].units;
                    taken |= run(unit[n], units), low = std::min<std::uint32_t>(low, unit[n]), high = std::max<std::uint32_t>(high, unit[n] + units);
                }
                const int spoilt = __builtin_popcountll(starts(~taken_[r], kTall)) - __builtin_popcountll(starts(~taken, kTall));
                if (room >= 0 && (fit != most ? fit < most : spoilt != spoils ? spoilt > spoils : with_rest(high - low) >= height)) continue;
                room = r, most = fit, spoils = spoilt, height = with_rest(high - low);
                std::copy(unit, unit + count, best);
            }
            if (room < 0) {
                std::uint32_t at = 0;
                if (!find_room(versions_[lists_[left[0]].version].units, room, at)) return no_place(versions_[lists_[left[0]].version].units);
                std::fill(best, best + count, static_cast<std::uint8_t>(255));
                best[0] = static_cast<std::uint8_t>(at);
            }
            std::uint32_t low = kUnits, high = 0;
            bool deep = false;
            for (int n = 0; n < count; ++n) {
                if (best[n] == 255) continue;
                low = std::min<std::uint32_t>(low, best[n]), high = std::max<std::uint32_t>(high, best[n] + versions_[lists_[left[n]].version].units);
                deep |= lists_[left[n]].depth != 0;
            }
            height = with_rest(high - low), low = std::min(low, kUnits - height);
            TRACE("[plan] %d of %d in one, in room %d, rows %u to %u\n", most, count, room, low * kUnit, (low + height) * kUnit);
            to_.together(static_cast<std::uint32_t>(room), low * kUnit, height * kUnit, deep);
            ++g_planned.scenes;
            int rest = 0;
            for (int n = 0; n < count; ++n) {
                if (best[n] == 255) {
                    left[rest++] = left[n];
                    continue;
                }
                List &l = lists_[left[n]];
                Version &v = versions_[l.version];
                settle(v, room, best[n]);
                v.print = 0;
                plan(l);
                trace(l);
                to_.bind(here(l.version), l.depth, l.depth ? kOwn | kNew | kLast : 0);
                hand_over(l);
            }
            count = rest;
        }
    }
    void no_place(std::uint32_t units) const {
        std::fprintf(stderr, "[plan] no place left for a small picture of %u rows:", units * kUnit);
        for (const std::uint64_t taken : taken_) std::fprintf(stderr, " %016llX", static_cast<unsigned long long>(taken));
        std::fprintf(stderr, "\n");
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        for (int n = 0; n < kVersions; ++n)
            if (const Version &v = versions_[n]; v.used) std::fprintf(stderr, "[plan]   %d: %s, %d units at %d in %d%s%s, list %d, %d look at it\n", n, g_trace.name(v.target), v.units, v.unit, v.room, v.current ? ", current" : "", v.kept ? ", kept" : "", v.list, v.lookers);
#endif
    }
    bool only_wipes(const List &l, std::uint32_t &paint) const {
        if (l.draws.size() != 1 || l.depth) return false;
        const Draw &d = l.draws[0];
        const PixelKey k = d.pixel;
        if (k.texture || k.blend || k.fog || !k.write_rgb || !k.write_a || !plain(k) || d.depth != Depth::Always || d.depth_write || d.view || d.stream || d.indices != 6) return false;
        Square all{1e9f, 1e9f, -1e9f, -1e9f, 0};
        bool first = true;
        const Small &s = small_[versions_[l.version].target & ~kSmall];
        return each_corner(d, [&](const GpuVertex &v) {
            std::uint32_t own;
            std::memcpy(&own, &v.r, 4);
            if (std::exchange(first, false)) paint = own;
            const float x = static_cast<float>(v.x) * d.scale[0] + d.offset[0] + 0.5f, y = static_cast<float>(v.y) * d.scale[1] + d.offset[1] + 0.5f;
            all.x0 = std::min(all.x0, x), all.y0 = std::min(all.y0, y), all.x1 = std::max(all.x1, x), all.y1 = std::max(all.y1, y);
            return own == paint;
        }) && all.x0 < 0.6f && all.y0 < 0.6f && all.x1 > static_cast<float>(s.width) - 0.6f && all.y1 > static_cast<float>(s.height) - 0.6f;
    }
    std::uint32_t print_of(const List &l) const {
        if (l.draws.size() != 1) return 0;
        const Draw &d = l.draws[0];
        if (d.pixel.texture || d.pixel.blend || d.pixel.fog || d.indices > 6 || d.depth != Depth::Always || d.depth_write || !plain(d.pixel)) return 0;
        std::uint32_t print = 2166136261u;
        const auto add = [&print](const void *from, std::size_t bytes) {
            for (std::size_t n = 0; n < bytes; ++n) print = (print ^ static_cast<const std::uint8_t *>(from)[n]) * 16777619u;
        };
        add(&d.pixel, 4), add(d.scale, 8), add(d.offset, 8), add(d.scissor, 8);
        return each_corner(d, [&](const GpuVertex &v) { return add(&v.x, 4), add(&v.r, 4), true; }) ? print | 1u : 0;
    }
    void single(int k) {
        List &l = lists_[k];
        if (l.version >= 0) {
            Version &v = versions_[l.version];
            const std::uint32_t print = print_of(l);
            if (print && v.room >= 0 && print == v.print) {
                ++g_planned.left_out;
                return;
            }
            v.print = print;
        }
        if (l.version < 0 && !l.from.empty()) join_passes(l);
        if (l.version < 0 && l.wide.size() > 1) fold(l);
        plan(l);
        trace(l);
        if (l.depth) {
            DepthUse &use = depth_use(l.depth);
            for (const Draw &d : l.draws) use.written |= d.indices && d.depth_write;
            if (!use.written)
                for (Draw &d : l.draws)
                    if (d.depth == Depth::GreaterEqual) d.depth = Depth::Always;
        }
        bool deep = false;
        for (const Draw &d : l.draws) deep |= d.indices && (d.depth != Depth::Always || d.depth_write);
        if (deep && std::exchange(depth_use(l.depth).fresh, false)) l.clears = true;
        if (l.version >= 0) {
            Version &v = versions_[l.version];
            int room = 0;
            std::uint32_t unit = 0;
            if (v.room < 0) {
                if (!find_room(v.units, room, unit)) return;
                settle(v, room, unit);
            }
            if (!deep && with_rest(v.units) == v.units) to_.together(static_cast<std::uint32_t>(v.room), v.unit * kUnit, v.units * kUnit, false);
            to_.bind(here(l.version), deep ? l.depth : 0, deep && l.clears ? kNew : 0);
        } else to_.bind(l.color, deep ? l.depth : 0, deep && l.clears ? kNew : 0);
        if (l.version >= 0) hand_over(l);
        else {
            for (std::size_t n = 0; n < l.draws.size(); ++n) {
                if (n + 4 < l.draws.size()) prefetch(l.draws[n + 4]);
                if (Draw &d = l.draws[n]; d.indices && !ready(d)) d.indices = 0;
            }
            const Kept &k = keep(l, deep);
            to_.draw_all(k.draws.data(), static_cast<std::uint32_t>(k.draws.size()));
        }
        ++g_planned.scenes;
    }
    struct Kept {
        Handle color, depth;
        unsigned how;
        bool tone;
        std::uint32_t table[256];
        std::vector<Draw> draws;
    };
    struct Book {
        std::vector<std::unique_ptr<View>> views;
        std::size_t views_used = 0;
        std::vector<std::unique_ptr<Kept>> lists;
        std::uint32_t lists_used = 0, picture = 0;
    };
    void turn_over() {
        last_ = book_, book_ = nullptr;
        for (const std::unique_ptr<Book> &b : books_)
            if (b.get() != last_ && to_.told(b->picture)) book_ = b.get();
        if (!book_) books_.push_back(std::make_unique<Book>()), book_ = books_.back().get();
        book_->views_used = 0, book_->lists_used = 0;
    }
    Kept &keep(List &l, bool deep) {
        if (!book_->lists_used) lists_kept_ = 0;
        for (const int n : l.versions) versions_[n].shown = true;
        if (book_->lists_used == book_->lists.size()) book_->lists.push_back(std::make_unique<Kept>());
        Kept &k = *book_->lists[book_->lists_used++];
        k.color = l.color, k.depth = deep ? l.depth : 0, k.how = deep && l.clears ? kNew : 0;
        if ((k.tone = l.tone)) std::memcpy(k.table, tone_, sizeof tone_);
        k.draws.swap(l.draws);
        return k;
    }
    bool in_between(std::uint32_t of, unsigned later) {
        if (std::exchange(spoilt_, false)) return between::not_possible(true), false;
        Size size;
        for (const Size &s : sizes_)
            if (s.handle == shown_.target) size = s;
        bool drawn = false;
        for (std::uint32_t n = 0; n < lists_kept_; ++n) drawn |= last_->lists[n]->color == shown_.target;
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (static const bool tell = std::getenv("PS2_BETWEEN_TELL"); tell) {
            std::fprintf(stderr, "[between] frame %llu: %u is shown, drawn to", static_cast<unsigned long long>(frame_count()), shown_.target);
            for (std::uint32_t n = 0; n < lists_kept_; ++n) std::fprintf(stderr, " %u", last_->lists[n]->color);
            std::fprintf(stderr, "; %zu views\n", last_->views_used);
        }
#endif
        if (!size.handle || !drawn) return between::not_possible(false), false;
        std::uint32_t worked_out = 0;
        for (std::uint32_t n = 0; n < lists_kept_; ++n)
            for (const Draw &d : last_->lists[n]->draws)
                if (!d.view && d.stream && d.depth != Depth::Always) worked_out += d.indices;
        if (worked_out > 10000) return between::not_possible(false), false;
        static_assert(sizeof last_->views[0] == sizeof(const View *));
        if (!motion_.prepare(reinterpret_cast<const View *const *>(last_->views.data()), static_cast<std::uint32_t>(last_->views_used), of, later)) return false;
        if (!other_.handle || other_.width != size.width || other_.height != size.height || other_.lines != size.lines) {
            if (other_.handle) to_.free_target(other_.handle);
            other_ = size;
            other_.handle = to_.target(size.width, size.height, false, size.lines);
        }
        if (!other_.handle) return false;
        const auto instead = [this](Handle h) { return h == shown_.target ? other_.handle : h; };
        const auto looks = [this](Handle h) { return h == shown_.target ? other_.handle : h && (h == before_ || h == other_.handle) ? shown_.target : h; };
        View moved_view;
        const View *view = nullptr;
        for (std::uint32_t n = 0; n < lists_kept_; ++n) {
            const Kept &k = *last_->lists[n];
            if (k.tone) to_.tone(k.table);
            to_.bind(instead(k.color), k.depth, k.how);
            for (const Draw &was : k.draws) {
                if (!was.indices) continue;
                Draw d = was;
                d.texture = looks(d.texture), d.other = looks(d.other);
                if (d.view) {
                    if (d.view != view) {
                        view = d.view;
                        copy_words(&moved_view, view, static_cast<std::uint32_t>(view->bytes()));
                        motion_.move(moved_view);
                    }
                    d.view = &moved_view, d.view_serial ^= 0x80000000u;
                }
                else if (!d.stream) d.before = true;
                else if (d.depth != Depth::Always && !moved(d)) continue;
                to_.draw(d);
            }
        }
        to_.present(other_.handle, shown_.x, shown_.y, shown_.width, shown_.height);
        ends_[number_ % std::size(ends_)] = to_.next_frame();
        newer_ = true;
        return true;
    }
    bool moved(Draw &d) {
        const std::uint16_t *const which = stream_.indices + d.first_index;
        const GpuVertex *const from = stream_.vertices + d.first_vertex;
        std::uint32_t low = 0xFFFF, high = 0, first_vertex = 0, first_index = 0;
        for (std::uint32_t n = 0; n < d.indices; ++n) low = std::min<std::uint32_t>(low, which[n]), high = std::max<std::uint32_t>(high, which[n]);
        GpuVertex *const to = to_.vertices(high - low + 1, first_vertex);
        std::uint16_t *const i = to ? to_.indices(d.indices, first_index) : nullptr;
        if (!i) return false;
        if (!motion_.move(d, from + low, to, high - low + 1)) std::memcpy(static_cast<void *>(to), from + low, (high - low + 1) * sizeof(GpuVertex));
        for (std::uint32_t n = 0; n < d.indices; ++n) i[n] = static_cast<std::uint16_t>(which[n] - low);
        d.first_vertex = first_vertex, d.first_index = first_index;
        d.stream = false;
        return true;
    }
    void hand_over(List &l) {
        for (Draw &d : l.draws)
            if (d.indices && ready(d)) to_.draw(d);
    }
    bool ready(Draw &d) {
        if (d.texture & kVersion) d.texture = here(static_cast<int>(d.texture & ~kVersion));
        if (d.other & kVersion) d.other = here(static_cast<int>(d.other & ~kVersion));
        return !((d.texture | d.other) & (kVersion | kSmall)) && (d.texture || !d.pixel.texture || d.pixel.own) && (d.other || !d.pixel.shine());
    }

    void trace([[maybe_unused]] const List &l) const {
#if !defined(PS2_VITA) && !defined(PS2_PLAIN)
        if (!g_trace.on()) return;
        std::fprintf(stderr, "[plan] %s with %s%s, %zu draws, looks at", g_trace.name(l.version >= 0 ? versions_[l.version].target : l.color), g_trace.name(l.depth), l.own ? " (own)" : l.clears ? " (cleared)" : "", l.draws.size());
        for (const int n : l.versions) std::fprintf(stderr, " %s(%d)", g_trace.name(versions_[n].target), n);
        for (const Handle h : l.from) std::fprintf(stderr, " %s", g_trace.name(h));
        std::fprintf(stderr, "%s\n", l.tone ? " (tone)" : "");
        static const bool all = std::getenv("PS2_PLAN_LONG") != nullptr;
        if (all && l.draws.size() >= 5)
            for (std::size_t n = 0; n < l.draws.size(); ++n) {
                const Draw &d = l.draws[n];
                if (!d.indices) continue;
                const PixelKey k = d.pixel;
                std::fprintf(stderr, "[long] %3zu %08X %s%s%s%s%s%s%s %s%u%u%u%u fix %.3f test %u %.1f..%.1f date %u wr %u%u depth %d%s tex %u%s a %u..%u va %u..%u, %u triangles, z * %g + %g, window %u %u %u %u", n, k.bits, d.view ? "model" : d.stream ? "strip" : "shape", k.texture ? " tex" : "", k.texture_alpha ? " tcc" : "", k.fog ? " fog" : "", k.own ? " own" : "", k.special ? " special" : "", k.tone ? " tone" : "",
                             k.unit ? "unit " : k.blend ? "blend " : "no ", k.a, k.b, k.c, k.d, static_cast<double>(d.fix), k.alpha_test, static_cast<double>(d.alpha_low) * 255, static_cast<double>(d.alpha_high) * 255, k.date, k.write_rgb, k.write_a, static_cast<int>(d.depth), d.depth_write ? "w" : "", d.texture & ~kVersion, d.from_target ? "t" : "", d.texture_least, d.texture_most, d.alpha_least, d.alpha_most, d.indices / 3,
                             static_cast<double>(d.scale[2]), static_cast<double>(d.offset[2]), d.scissor[0], d.scissor[1], d.scissor[2], d.scissor[3]);
                if (d.view && d.view->look == Look::Lamps) {
                    std::fprintf(stderr, "; lamps' alpha");
                    for (const int w : {3, 4, 5, 6, 7, 11, 12, 13, 14, 15}) std::fprintf(stderr, " %g", static_cast<double>(d.view->light[w][3]));
                }
                if (d.view) std::fprintf(stderr, "; first %u/%u view %u z %g + %g, rows %g %g %g %g / %g %g %g %g, look %d turn %d", d.first_vertex, d.first_index, d.view_serial, static_cast<double>(d.view->scale[2]), static_cast<double>(d.view->base[2]), static_cast<double>(d.view->matrix[0][2]), static_cast<double>(d.view->matrix[1][2]), static_cast<double>(d.view->matrix[2][2]), static_cast<double>(d.view->matrix[3][2]), static_cast<double>(d.view->matrix[0][3]), static_cast<double>(d.view->matrix[1][3]), static_cast<double>(d.view->matrix[2][3]), static_cast<double>(d.view->matrix[3][3]), static_cast<int>(d.view->look), d.view->turn);
                else if (const GpuVertex *const v = d.stream ? stream_.vertices : vertices_) {
                    const std::uint16_t *const i = d.stream ? stream_.indices : indices_;
                    for (std::uint32_t c = 0; c < std::min(d.indices, 6u); ++c) {
                        const GpuVertex &g = v[d.first_vertex + i[d.first_index + c]];
                        std::fprintf(stderr, " (%.2f %.2f %g; %.4f %.4f; %u %u %u %u)", static_cast<double>(static_cast<float>(g.x) * d.scale[0] + d.offset[0]), static_cast<double>(static_cast<float>(g.y) * d.scale[1] + d.offset[1]), static_cast<double>(g.z * d.scale[2] + d.offset[2]), static_cast<double>(g.s / g.q * d.texture_scale[0] + d.texture_offset[0]), static_cast<double>(g.t / g.q * d.texture_scale[1] + d.texture_offset[1]), g.r, g.g, g.b, g.a);
                    }
                }
                std::fprintf(stderr, "\n");
            }
        if (l.draws.size() < 5)
            for (const Draw &d : l.draws)
                std::fprintf(stderr, "[plan]     key %08X texture %u%s%s%s%s depth %d%s, %u indices, scale %.3f %.3f offset %.3f %.3f, window %u %u %u %u, fix %.3f\n", d.pixel.bits, d.texture & ~kVersion, d.from_target ? " (target)" : "", d.covers ? " covers" : "", d.pixel.own ? " own" : "", d.view ? " model" : "", static_cast<int>(d.depth), d.depth_write ? "w" : "",
                             d.indices, static_cast<double>(d.texture_scale[0]), static_cast<double>(d.texture_scale[1]), static_cast<double>(d.texture_offset[0]), static_cast<double>(d.texture_offset[1]), d.scissor[0], d.scissor[1], d.scissor[2], d.scissor[3], static_cast<double>(d.fix));
        if (all && l.draws.size() < 5)
            for (const Draw &d : l.draws) {
                std::fprintf(stderr, "[corners]");
                each_corner(d, [&](const GpuVertex &g) {
                    std::fprintf(stderr, " (%.2f %.2f %g; %.4f %.4f; %u %u %u %u)", static_cast<double>(static_cast<float>(g.x) * d.scale[0] + d.offset[0]), static_cast<double>(static_cast<float>(g.y) * d.scale[1] + d.offset[1]), static_cast<double>(g.z * d.scale[2] + d.offset[2]), static_cast<double>(g.s / g.q * d.texture_scale[0] + d.texture_offset[0]), static_cast<double>(g.t / g.q * d.texture_scale[1] + d.texture_offset[1]), g.r, g.g, g.b, g.a);
                    return true;
                });
                std::fprintf(stderr, "\n");
            }
#endif
    }

    static bool goes_on(const Draw &a, const Draw &b) {
        const PixelKey k = a.pixel;
        if (k.bits != b.pixel.bits || a.texture != b.texture || a.first_index + a.indices != b.first_index || a.first_vertex != b.first_vertex || !a.view != !b.view) return false;
        if (a.view ? !a.view_serial || a.view_serial != b.view_serial : false) return false;
        if (a.stream != b.stream || a.before != b.before || a.covers || b.covers || k.special || k.own || k.tone || a.from_target || a.palette != b.palette || a.depth != b.depth || a.depth_write != b.depth_write || a.linear != b.linear) return false;
        if (std::memcmp(a.offset, b.offset, sizeof a.offset) || std::memcmp(a.scale, b.scale, sizeof a.scale) || std::memcmp(a.edge, b.edge, sizeof a.edge)) return false;
        if ((k.scissor && std::memcmp(a.scissor, b.scissor, sizeof a.scissor)) || (k.fog && std::memcmp(a.fog, b.fog, sizeof a.fog)) || (k.alpha_bits && std::memcmp(a.bits, b.bits, sizeof a.bits))) return false;
        if ((k.alpha_test && (a.alpha_low != b.alpha_low || a.alpha_high != b.alpha_high)) || (k.blend && k.c == 2 && a.fix != b.fix)) return false;
        return !k.texture || (!std::memcmp(a.texture_scale, b.texture_scale, sizeof a.texture_scale) && !std::memcmp(a.texture_offset, b.texture_offset, sizeof a.texture_offset) && !(k.clamp && std::memcmp(a.clamp, b.clamp, sizeof a.clamp)));
    }

    static void prefetch(const Draw &d) {
        const char *const at = reinterpret_cast<const char *>(&d);
        __builtin_prefetch(at), __builtin_prefetch(at + 32), __builtin_prefetch(at + 96);
    }
    void plan(List &l) {
        bool color = true, alpha = true, depth = true;
        Draw *next = nullptr;
        bool next_alpha = true, next_depth = true;
        for (std::size_t n = l.draws.size(); n--;) {
            Draw &d = l.draws[n];
            if (n >= 4) prefetch(l.draws[n - 4]);
            if (!d.indices) continue;
            PixelKey &k = d.pixel;
            const bool through = k.tone && !k.special;
            const auto leave_out = [&] {
                d.indices = 0;
                ++g_planned.left_out;
            };
            if (d.view) k.straight = 1;
            if (!simplify_test(d)) {
                leave_out();
                continue;
            }
            faint(d);
            simplify_blending(d);
            if (!depth) d.depth_write = false;
            if (!d.depth_write && !(k.write_rgb && color) && !(k.write_a && alpha)) {
                leave_out();
                continue;
            }
            if (next && k.alpha_test + next->pixel.alpha_test == 3 && d.first_index == next->first_index && d.indices == next->indices && d.view == next->view && d.first_vertex == next->first_vertex && d.stream == next->stream &&
                d.alpha_low == next->alpha_low && d.alpha_high == next->alpha_high && (!next_depth || d.depth_write == next->depth_write || d.alpha_high - d.alpha_low < 0.006f) && d.depth == next->depth && d.texture == next->texture && d.palette == next->palette) {
                PixelKey a = k, b = next->pixel;
                a.alpha_test = b.alpha_test = 0;
                a.unit = b.unit = 0;
                if (!next_alpha) b.write_a = a.write_a;
                if (a.bits == b.bits) {
                    if (next_depth && k.alpha_test == 1) d.depth_write = next->depth_write;
                    next->indices = 0;
                    k.alpha_test = 0;
                    ++g_planned.joined;
                    alpha = next_alpha;
                    if (!next_depth) d.depth_write = false;
                    depth = next_depth;
                }
            }
            if (!alpha && !k.write_rgb) k.write_a = 0;
            if (!k.write_rgb && !k.write_a && plain(k)) k.bits = 0;
            if (!alpha && k.write_rgb && !k.blend && !k.alpha_bits && !through) k.write_a = 1, k.unit = 0;
            const bool leaves_alpha = alpha, leaves_depth = depth;
            if (k.blend && (!k.write_a || !alpha)) {
                if (unit_does(d)) k.unit = 1, ++g_planned.by_unit;
                else if (only_adds(d)) k.unit = 1, k.c = 3, ++g_planned.by_unit;
            }
            if (d.covers && d.depth == Depth::Always && !k.alpha_test && !k.date && !k.lines && !k.scissor) {
                if (k.write_rgb && !k.blend && !through && !k.own) color = false;
                if (k.write_a && !k.alpha_bits && !through && !k.own) alpha = false;
                if (d.depth_write) depth = false;
            }
            if (k.own || through || (k.blend && (k.a == 1 || k.b == 1 || k.d == 1))) color = true;
            if (k.own || through || k.date || k.alpha_bits || (k.blend && k.c == 1 && !k.opaque_target) || k.shine()) alpha = true;
            if (d.depth == Depth::GreaterEqual || d.depth == Depth::Greater) depth = true;
            if (next && goes_on(d, *next)) {
                d.indices += std::exchange(next->indices, 0u);
                d.alpha_least = std::min(d.alpha_least, next->alpha_least), d.alpha_most = std::max(d.alpha_most, next->alpha_most);
                ++g_planned.went_on;
            }
            next = &d;
            next_alpha = leaves_alpha;
            next_depth = leaves_depth;
        }
    }

    struct Glimpse {
        int stage = 0;
        Handle small = 0, depth = 0, large = 0;
        Draw copy, reduce;
        Map map;
        float wide = 0, high = 0, z = 0;
    } glimpse_;
    Square own_part_{};
    bool releasing_ = false;
    Handle asked_ = 0, squares_on_ = 0;
    float boards_[256][15][4] = {};
    const float (*board_)[4] = nullptr;
    float board_by_[3] = {};
    std::uint32_t asking_ = 0;
    unsigned boards_used_ = 0;

    Backend &to_;
    Handle bound_ = 0, depth_ = 0;
    int list_ = -1;
    std::vector<Small> small_;
    Version versions_[kVersions];
    int pinned_ = -1;
    std::uint64_t taken_[kRooms] = {};
    List lists_[kLists];
    std::uint64_t waiting_ = 0;
    std::uint32_t serial_ = 0, turn_ = 1;
    struct Mean { Handle to = 0, of = 0; int count = 0; std::uint32_t turn = 0, serial = 0; } means_[4];
    unsigned means_used_ = 0;
    std::uint32_t means_turn_ = 0;
    struct Size { Handle handle = 0; std::uint32_t width = 0, height = 0, lines = 0; };
    struct { Handle target = 0; float x = 0, y = 0, width = 0, height = 0; } shown_;
    Handle before_ = 0;
    bool newer_ = false;
    std::vector<Size> sizes_;
    Size other_;
    std::vector<std::unique_ptr<Book>> books_;
    Book *book_ = nullptr, *last_ = nullptr;
    std::uint32_t lists_kept_ = 0;
    bool keep_wanted_ = false, keeping_ = false, spoilt_ = false;
    std::uint64_t freed_[kRooms] = {};
    std::uint32_t tone_[256] = {};
    bool curved_ = false;
    std::vector<Format> formats_;
    std::uint32_t number_ = 0, finished_ = 0, held_ = 0;
    std::uint32_t ends_[16] = {};
    between::Motion motion_;
    float places_[64][15][4];
    unsigned places_used_ = 0;
    std::vector<DepthUse> depths_;
    std::vector<Handle> later_[2];
    std::uint32_t seen_ = 0;
    GpuVertex *vertices_ = nullptr;
    std::uint16_t *indices_ = nullptr;
    Stream stream_;
};

}

std::unique_ptr<Backend> make_planner(Backend *to) { return std::make_unique<Planner>(to); }

Planned take_planned() { return std::exchange(g_planned, Planned{}); }

}
