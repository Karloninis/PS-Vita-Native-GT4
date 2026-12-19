#include "ps2/disc.hpp"

#include "gs/queue.hpp"
#include "spans.hpp"
#include "iop/aside.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>

namespace ps2::disc {

namespace {

std::FILE *g_file = nullptr;
Reader g_reader;
Probe g_probe;
std::uint64_t g_size = 0;
std::uint32_t g_layer1 = 0;
std::map<std::string, Entry> g_index;

struct Order {
    std::uint64_t offset = 0;
    std::size_t bytes = 0, room = 0, got = 0;
    std::unique_ptr<std::uint8_t[]> data;
};
constexpr std::uint32_t kOrders = 8;
constexpr std::size_t kMost = 4u << 20;
Order g_orders[kOrders];
std::atomic<std::uint32_t> g_ordered{0}, g_filled{0};
std::uint32_t g_kept = 0;
std::atomic<bool> g_helped{false};
std::mutex g_reading;

std::size_t fetch(std::uint64_t offset, void *out, std::size_t bytes) {
    const std::lock_guard<std::mutex> one(g_reading);
    return g_reader(offset, out, bytes);
}

Order *ordered(std::uint64_t offset, std::size_t bytes, std::uint32_t &number) {
    for (number = g_kept; number != g_ordered.load(std::memory_order_relaxed); ++number) {
        Order &o = g_orders[number % kOrders];
        if (o.bytes == bytes && o.offset == offset) return &o;
    }
    return nullptr;
}

bool filled(std::uint32_t number) { return static_cast<std::int32_t>(g_filled.load(std::memory_order_acquire) - number) > 0; }

enum class Ordered { yes, later, never };

Ordered order(std::uint64_t offset, std::size_t bytes) {
    const std::uint32_t number = g_ordered.load(std::memory_order_relaxed);
    if (number - g_kept == kOrders) {
        if (!filled(g_kept)) return Ordered::later;
        ++g_kept;
    }
    Order &o = g_orders[number % kOrders];
    if (o.room < bytes || o.room > 4 * bytes + (256u << 10)) {
        o.data.reset();
        o.data.reset(new (std::nothrow) std::uint8_t[bytes]);
        o.room = o.data ? bytes : 0;
        if (!o.data) return Ordered::never;
    }
    o.offset = offset;
    o.bytes = bytes;
    o.got = 0;
    g_ordered.store(number + 1, std::memory_order_release);
    gs::queue::notify(g_ordered);
    return Ordered::yes;
}

std::uint32_t u32(const std::uint8_t *p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

std::string upper(std::string s) {
    for (char &c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

void walk(std::uint32_t base, std::uint32_t lba, std::uint32_t size, const std::string &prefix, int depth) {
    if (depth > 16) return;
    std::vector<std::uint8_t> data((size + kSector - 1) / kSector * kSector);
    if (!read(base + lba, static_cast<std::uint32_t>(data.size() / kSector), data.data())) return;
    std::size_t off = 0;
    while (off < size) {
        const std::uint8_t length = data[off];
        if (!length) {
            off = (off / kSector + 1) * kSector;
            continue;
        }
        const std::uint8_t *rec = &data[off];
        off += length;
        const std::uint8_t name_len = rec[32];
        std::string name(reinterpret_cast<const char *>(rec + 33), name_len);
        if (name_len == 1 && (name[0] == 0 || name[0] == 1)) continue;
        const auto semi = name.find(';');
        if (semi != std::string::npos) name = name.substr(0, semi);
        const std::string path = prefix + upper(name);
        const bool dir = rec[25] & 2;
        const Entry entry{base + u32(rec + 2), u32(rec + 10), dir};
        g_index[path] = entry;
        if (dir) walk(base, u32(rec + 2), u32(rec + 10), path + "/", depth + 1);
    }
}

void index_layer(std::uint32_t pvd_sector, std::uint32_t base) {
    std::uint8_t pvd[kSector];
    if (!read(pvd_sector, 1, pvd) || std::memcmp(pvd, "\x01" "CD001", 6) != 0) return;
    walk(base, u32(pvd + 158), u32(pvd + 166), "", 0);
}

}

bool open(const std::string &path) {
    g_file = std::fopen(path.c_str(), "rb");
    if (!g_file) return false;
#if defined(_WIN32)
    _fseeki64(g_file, 0, SEEK_END);
    const std::uint64_t size = static_cast<std::uint64_t>(_ftelli64(g_file));
#else
    fseeko(g_file, 0, SEEK_END);
    const std::uint64_t size = static_cast<std::uint64_t>(ftello(g_file));
#endif
    std::FILE *file = g_file;
    return open(path, size, [file](std::uint64_t offset, void *out, std::size_t bytes) {
#if defined(_WIN32)
        _fseeki64(file, static_cast<long long>(offset), SEEK_SET);
#else
        fseeko(file, static_cast<off_t>(offset), SEEK_SET);
#endif
        return std::fread(out, 1, bytes, file);
    });
}

bool open(const std::string &name, std::uint64_t size, Reader reader, Probe probe) {
    g_reader = std::move(reader);
    g_probe = std::move(probe);
    g_size = size;
    g_index.clear();
    index_layer(16, 0);
    std::uint8_t pvd[kSector];
    read(16, 1, pvd);
    const std::uint32_t layer0 = u32(pvd + 80);
    for (std::uint32_t s = layer0; s < layer0 + 64 && static_cast<std::uint64_t>(s) * kSector < g_size; ++s) {
        std::uint8_t probe[kSector];
        if (read(s, 1, probe) && std::memcmp(probe, "\x01" "CD001", 6) == 0) {
            g_layer1 = s - 16;
            index_layer(s, g_layer1);
            break;
        }
    }
    std::fprintf(stderr, "[disc] %s: %zu files, %llu sectors, layer 1 at %u\n", name.c_str(), g_index.size(),
                 static_cast<unsigned long long>(g_size / kSector), g_layer1);
    return true;
}

bool is_open() { return static_cast<bool>(g_reader); }

bool read(std::uint32_t sector, std::uint32_t count, void *out) {
    if (!g_reader) return false;
    PS2_SPAN_OF(iop::aside::track(), kDisc);
    const std::size_t want = static_cast<std::size_t>(count) * kSector;
    const std::uint64_t from = static_cast<std::uint64_t>(sector) * kSector;
    std::size_t got;
    if (const std::uint8_t *const there = held(sector, count, &got)) {
        std::memcpy(out, there, got);
        release(sector, count);
    } else {
        got = fetch(from, out, want);
    }
    if (got < want) std::memset(static_cast<std::uint8_t *>(out) + got, 0, want - got);
    return got > 0 || !count;
}

bool ready(std::uint32_t sector, std::uint32_t count) {
    const std::uint64_t from = static_cast<std::uint64_t>(sector) * kSector;
    const std::size_t bytes = static_cast<std::size_t>(count) * kSector;
    if (g_probe && !g_probe(from, bytes)) return false;
    if (!g_helped.load(std::memory_order_relaxed) || !bytes || bytes > kMost) return true;
    std::uint32_t number;
    if (ordered(from, bytes, number)) return filled(number);
    return order(from, bytes) == Ordered::never;
}

const std::uint8_t *held(std::uint32_t sector, std::uint32_t count, std::size_t *got) {
    std::uint32_t number;
    const Order *const o = g_helped.load(std::memory_order_relaxed) ? ordered(static_cast<std::uint64_t>(sector) * kSector, static_cast<std::size_t>(count) * kSector, number) : nullptr;
    if (!o || !filled(number)) return nullptr;
    *got = o->got;
    return o->data.get();
}

void release(std::uint32_t sector, std::uint32_t count) {
    std::uint32_t number;
    if (Order *const o = ordered(static_cast<std::uint64_t>(sector) * kSector, static_cast<std::size_t>(count) * kSector, number); o && filled(number)) {
        o->bytes = 0;
        if (o->room > 512u << 10) o->data.reset(), o->room = 0;
    }
    while (g_kept != g_ordered.load(std::memory_order_relaxed) && filled(g_kept) && !g_orders[g_kept % kOrders].bytes) ++g_kept;
}

void run_thread() {
    gs::queue::role() = gs::queue::Role::Disc;
    g_helped.store(true);
    for (std::uint32_t number = g_filled.load(std::memory_order_relaxed);; ++number) {
        while (g_ordered.load(std::memory_order_acquire) == number) gs::queue::wait(g_ordered, number);
        Order &o = g_orders[number % kOrders];
        o.got = fetch(o.offset, o.data.get(), o.bytes);
        g_filled.store(number + 1, std::memory_order_release);
    }
}

std::optional<Entry> find(const std::string &raw) {
    std::string path = raw;
    const auto colon = path.find(':');
    if (colon != std::string::npos) path = path.substr(colon + 1);
    std::replace(path.begin(), path.end(), '\\', '/');
    const auto semi = path.find(';');
    if (semi != std::string::npos) path = path.substr(0, semi);
    while (!path.empty() && path.front() == '/') path.erase(path.begin());
    auto it = g_index.find(upper(path));
    if (it == g_index.end()) return std::nullopt;
    return it->second;
}

std::uint32_t layer1_start() { return g_layer1; }
std::uint64_t sector_count() { return g_size / kSector; }

}
