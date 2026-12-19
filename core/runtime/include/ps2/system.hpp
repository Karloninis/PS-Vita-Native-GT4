#pragma once

#include "cpu.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps2 {

inline constexpr std::uint64_t kEeClock = 294912000ull;
inline constexpr std::uint32_t kHandlerReturn = 0x00001000u;
inline constexpr std::uint32_t kIdle = 0x00001010u;

extern Cpu g_cpu;

struct Press {
    std::uint64_t frame;
    std::uint32_t frames;
    std::uint16_t buttons;
    std::uint8_t stick = 0;
};

struct Patch {
    std::uint8_t place;
    std::uint8_t bytes;
    std::uint32_t address;
    std::uint64_t value;
};

struct AxisPress {
    std::uint64_t frame;
    std::uint32_t frames;
    int axis;
    std::uint8_t value;
};

struct Options {
    bool trace_syscalls = false;
    bool trace_io = false;
    bool trace_threads = false;
    bool pal = true;
    bool widescreen = false;
    bool rate_forced = false;
    std::uint64_t max_frames = 0;
    std::string misses_path;
    std::string disc_path;
    bool trace_iop_modules = false;
    bool trace_iop_hle = false;
    std::string frames_dir;
    std::uint32_t frame_every = 60;
    std::vector<Press> presses;
    std::vector<AxisPress> axis_presses;
    std::vector<Patch> patches;
    std::function<void()> on_vblank;
    std::function<void(const std::string &name, const std::uint8_t *code, std::size_t size)> on_vu_program;
    std::string vu_record_dir;
    std::function<void(const std::string &token)> on_miss;
    bool interpret = false;
    std::string memcard_path;
    std::function<void()> on_memcard_saved;
    std::function<bool(std::uint8_t *card, std::size_t bytes)> new_card;
    std::function<void()> on_memcard_changed;
    std::string save_state_path;
    std::uint64_t save_state_frame = 0;
};

extern Options g_options;

struct ThreadContext {
    Reg128 r[32];
    Reg128 hi, lo;
    std::uint32_t sa, pc;
    std::uint32_t f[32];
    std::uint32_t facc, fcr31;
};

void save_context(const Cpu &c, ThreadContext &t);
void load_context(Cpu &c, const ThreadContext &t);

std::uint64_t now();
std::uint64_t hblank_cycles();
void set_budget(Cpu &c, std::int64_t cycles);
void schedule(int event, std::uint64_t at, std::function<void()> action);
std::uint64_t scheduled_at(int event);
bool preempt(Cpu &c);

bool has_code(std::uint32_t pc);
void raise_intc(unsigned cause);
void request_reschedule();
void request_iop_sync();

bool load_elf(const std::string &path, std::uint32_t &entry);
bool load_elf_data(const std::vector<std::uint8_t> &data, std::uint32_t &entry);
void boot(std::uint32_t entry, const std::vector<std::string> &args);
int run();
void halt(const std::string &reason);
bool save_state(const std::string &path);
bool load_state(const std::string &path);
bool load_state(const std::uint8_t *data, std::size_t size);
namespace state { class Stream; }
bool load_state(state::Stream &s);
bool halted();
const std::string &halt_reason();
std::uint64_t frame_count();

bool display_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);

struct WindowTarget {
    enum Kind { X11, Wayland, Canvas, Metal } kind = X11;
    void *display = nullptr;
    std::uint64_t window = 0;
    void *surface = nullptr;
    const char *selector = nullptr;
    std::uint32_t width = 0, height = 0;
};

bool attach_window(const WindowTarget &target);
void resize_window(std::uint32_t width, std::uint32_t height);
bool present_frame();
void init_graphics();
void start_render_thread();
void start_vu_thread();
void run_vu_thread();
void run_iop_thread();
struct IopCounts { std::uint32_t beside, in_place, held, waits; double waited_ms; };
IopCounts iop_counts();
void run_beside_thread();
void run_side_thread();
void run_sound_thread();
void flush_vu_thread();
void about_to_write(std::uint32_t address, std::uint32_t bytes);
void about_to_paint(const Cpu &c);
bool select_program(const std::string &name);
bool load_exec(Cpu &c, const std::string &path, const std::vector<std::string> &args);
const std::string &active_program();
double vu_thread_idle_ms();
double thread_waited_ms(int role);
extern std::atomic<bool> g_less_detail;
enum class Why { picture, list, vector_unit, pixels, beside, side, count };
struct Waits {
    double ms[static_cast<int>(Why::count)] = {};
    std::uint32_t times[static_cast<int>(Why::count)] = {};
};
Waits waits();
std::uint64_t vu1_interpreted_calls();
void post_present(bool drawn = true);
enum class Rendered { idle, presented, busy };
Rendered render_pending(bool surface, const std::function<void(const std::uint32_t *rgba, std::uint32_t width, std::uint32_t height)> &copy,
                        const std::function<void()> &before_present, double budget_ms);
void begin_frame(bool drawn);
bool pictures_waiting(std::uint32_t most);
bool scene();
bool leave_out_picture(const Cpu &c);
bool send_picture(std::uint32_t geometry, std::uint32_t textures);
extern bool (*decide_picture)();
extern bool (*in_a_hurry)();
extern bool (*blank_is_due)();
void wait_render_work(int timeout_ms);
void write_memory_card();
enum class First { on_its_way, hidden, over };
First first_start(std::uint16_t &buttons);
void name_driver(const char *name);
void real_constants();
void wake_render_thread();
bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool parse_press(const std::string &spec, Press &press);
bool parse_axis(const std::string &spec, AxisPress &press);
bool load_patches(const std::string &path);
double gpu_busy_ms();
void browser_yield();
std::uint64_t frames_run();
std::uint64_t primitives_drawn();
void set_pad_buttons(std::uint16_t pressed, int pad = 0);
void set_pad_axis(int axis, std::uint8_t value, int pad = 0);
void set_pad_pressure(int button, std::uint8_t value, int pad = 0);
void set_pad_connected(int pad, bool connected);
std::uint16_t pad_rumble(int pad = 0);
void set_audio_sink(std::function<void(const std::int16_t *samples, std::size_t frames)> sink);

}
