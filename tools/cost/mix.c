#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>
QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
enum { kCpuLoad, kCpuStore, kStackLoad, kStackStore, kSpillLoad, kSpillStore, kCheck, kCheckBranch, kAddMemory, kNote, kNoteMath, kBudget, kCall, kBranch, kLoad, kStore, kMoves, kConstant, kPushPop, kFloat, kOther, kKinds };
static const char *const names[kKinds] = {"registers from Cpu", "registers to Cpu", "PS2 stack load", "PS2 stack store", "spill load", "spill store", "pointer check", "its branch", "+ memory", "note", "note's address", "budget", "call/return", "branch", "load", "store", "move", "constant", "push/pop", "float/neon", "other"};
static uint64_t from, to; static int who = -1; static uint64_t count[kKinds], bytes[kKinds], all;
typedef struct { uint16_t of[kKinds], size[kKinds], total; } Block;
static uint64_t mark_at, frames, after;
static void ran(unsigned cpu, void *p) {
    if ((int)cpu != who || frames < after) return;
    const Block *b = p;
    for (int k = 0; k < kKinds; ++k) count[k] += b->of[k], bytes[k] += b->size[k];
    all += b->total;
}
static uint8_t *kinds;
static void frame(unsigned cpu, void *p) { ++frames; }
static void translated(qemu_plugin_id_t id, struct qemu_plugin_tb *tb) {
    const uint64_t pc = qemu_plugin_tb_vaddr(tb);
    if ((pc & ~1ull) == mark_at) { qemu_plugin_register_vcpu_tb_exec_cb(tb, frame, QEMU_PLUGIN_CB_NO_REGS, NULL); return; }
    if (pc < from || pc >= to) return;
    Block *b = g_new0(Block, 1);
    const size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t k = 0; k < n; ++k) {
        struct qemu_plugin_insn *i = qemu_plugin_tb_get_insn(tb, k);
        int kind = kinds[(qemu_plugin_insn_vaddr(i) - from) / 2];
        if (kind >= kKinds) kind = kOther;
        ++b->of[kind]; b->size[kind] += qemu_plugin_insn_size(i);
    }
    b->total = (uint16_t)n;
    qemu_plugin_register_vcpu_tb_exec_cb(tb, ran, QEMU_PLUGIN_CB_NO_REGS, b);
}
static void over(qemu_plugin_id_t id, void *p) {
    uint64_t size = 0;
    for (int k = 0; k < kKinds; ++k) size += bytes[k];
    for (int k = 0; k < kKinds; ++k) fprintf(stderr, "[mix] %-20s %5.1f%% of the instructions, %5.1f%% of their bytes\n", names[k], 100.0 * count[k] / all, 100.0 * bytes[k] / size);
    fprintf(stderr, "[mix] %.2f M instructions a frame, %.2f bytes each\n", all / 1e6 / (frames - after), (double)size / all);
}
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv) {
    for (int k = 0; k < argc; ++k) {
        char *eq = strchr(argv[k], '=');
        if (!eq) continue;
        if (!strncmp(argv[k], "from=", 5)) from = strtoull(eq + 1, 0, 0);
        else if (!strncmp(argv[k], "to=", 3)) to = strtoull(eq + 1, 0, 0);
        else if (!strncmp(argv[k], "who=", 4)) who = atoi(eq + 1);
        else if (!strncmp(argv[k], "mark=", 5)) mark_at = strtoull(eq + 1, 0, 0) & ~1ull;
        else if (!strncmp(argv[k], "after=", 6)) after = strtoull(eq + 1, 0, 0);
        else if (!strncmp(argv[k], "kinds=", 6)) { FILE *f = fopen(eq + 1, "rb"); kinds = malloc(1 << 25); memset(kinds, 255, 1 << 25); if (!f || !fread(kinds, 1, 1 << 25, f)) return 1; fclose(f); }
    }
    qemu_plugin_register_vcpu_tb_trans_cb(id, translated);
    qemu_plugin_register_atexit_cb(id, over, NULL);
    return 0;
}
