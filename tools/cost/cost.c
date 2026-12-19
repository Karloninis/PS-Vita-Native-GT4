#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

enum { THREADS = 8, FIELDS = 5 };
typedef struct { uint32_t tag[4]; uint8_t turn; } Set1;
typedef struct { uint32_t tag[16]; uint8_t turn; } Set2;
typedef struct { Set1 i[256], d[256]; uint32_t last_line; } Core;
static Core core[THREADS];
static Set2 l2[4096];
static uint32_t *counts[THREADS];
static uint64_t base, size, begin_at, end_at;
static char out[256] = "cost";
static volatile int on;

typedef struct { uint64_t pc; uint32_t insns, lines; uint32_t line[40]; uint8_t in[40]; int mark; } Block;

static inline int l1(Set1 *s, uint32_t line) {
    Set1 *e = &s[line & 255];
    const uint32_t t = line + 1;
    if (e->tag[0] == t || e->tag[1] == t || e->tag[2] == t || e->tag[3] == t) return 1;
    e->tag[e->turn++ & 3] = t;
    return 0;
}
static inline int second(uint32_t line) {
    Set2 *e = &l2[line & 4095];
    const uint32_t t = line + 1;
    for (int k = 0; k < 16; ++k) if (e->tag[k] == t) return 1;
    e->tag[e->turn++ & 15] = t;
    return 0;
}
static void save(void) {
    for (int c = 0; c < THREADS; ++c) {
        if (!counts[c]) continue;
        char name[300];
        snprintf(name, sizeof name, "%s.%d", out, c);
        FILE *f = fopen(name, "wb");
        fwrite(counts[c], 4 * FIELDS, size / 32, f);
        fclose(f);
    }
}
static void executed(unsigned int cpu, void *data) {
    const Block *b = data;
    if (b->mark == 1) { on = 1; return; }
    if (b->mark == 2) { if (on) { on = 0; save(); fprintf(stderr, "[cost] saved\n"); } return; }
    if (!on || cpu >= THREADS) return;
    uint32_t *const n = counts[cpu];
    if (!n) return;
    Core *const c = &core[cpu];
    for (uint32_t k = 0; k < b->lines; ++k) {
        const uint32_t line = b->line[k];
        const uint64_t at = (uint64_t)line * 32 - base;
        uint32_t *const to = at < size ? n + at / 32 * FIELDS : n;
        to[0] += b->in[k];
        if (line == c->last_line) continue;
        c->last_line = line;
        if (!l1(c->i, line)) { ++to[1]; if (!second(line)) ++to[2]; }
    }
}
static void touched(unsigned int cpu, qemu_plugin_meminfo_t info, uint64_t vaddr, void *data) {
    if (!on || cpu >= THREADS || !counts[cpu]) return;
    const uint64_t at = (uint64_t)(uintptr_t)data - base;
    uint32_t *const to = at < size ? counts[cpu] + at / 32 * FIELDS : counts[cpu];
    const uint32_t bytes = 1u << qemu_plugin_mem_size_shift(info);
    for (uint32_t line = (uint32_t)vaddr >> 5; line <= ((uint32_t)vaddr + bytes - 1) >> 5; ++line)
        if (!l1(core[cpu].d, line)) { ++to[3]; if (!second(line)) ++to[4]; }
}
static void translated(qemu_plugin_id_t id, struct qemu_plugin_tb *tb) {
    Block *b = g_new0(Block, 1);
    const size_t n = qemu_plugin_tb_n_insns(tb);
    b->pc = qemu_plugin_tb_vaddr(tb);
    b->mark = (b->pc & ~1ull) == begin_at ? 1 : (b->pc & ~1ull) == end_at ? 2 : 0;
    for (size_t k = 0; k < n; ++k) {
        struct qemu_plugin_insn *i = qemu_plugin_tb_get_insn(tb, k);
        const uint64_t pc = qemu_plugin_insn_vaddr(i);
        const uint32_t line = (uint32_t)(pc >> 5);
        if (!b->lines || b->line[b->lines - 1] != line) { if (b->lines < 40) b->line[b->lines++] = line; }
        ++b->in[b->lines - 1];
        ++b->insns;
        qemu_plugin_register_vcpu_mem_cb(i, touched, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW, (void *)(uintptr_t)pc);
    }
    qemu_plugin_register_vcpu_tb_exec_cb(tb, executed, QEMU_PLUGIN_CB_NO_REGS, b);
}
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv) {
    for (int k = 0; k < argc; ++k) {
        char *eq = strchr(argv[k], '=');
        if (!eq) continue;
        *eq++ = 0;
        if (!strcmp(argv[k], "base")) base = strtoull(eq, 0, 0);
        if (!strcmp(argv[k], "size")) size = strtoull(eq, 0, 0);
        if (!strcmp(argv[k], "begin")) begin_at = strtoull(eq, 0, 0) & ~1ull;
        if (!strcmp(argv[k], "end")) end_at = strtoull(eq, 0, 0) & ~1ull;
        if (!strcmp(argv[k], "out")) snprintf(out, sizeof out, "%s", eq);
    }
    for (int c = 0; c < THREADS; ++c) counts[c] = calloc(size / 32 + 1, 4 * FIELDS);
    qemu_plugin_register_vcpu_tb_trans_cb(id, translated);
    return 0;
}
