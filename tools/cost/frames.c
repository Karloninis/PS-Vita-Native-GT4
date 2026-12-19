#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

enum { THREADS = 8 };
enum { INSN = 11, CODE_L2 = 200, CODE_MEMORY = 1100, DATA_L2 = 140, READ = 1000, READ_ON = 250, WRITE_ON = 110 };
typedef struct { uint32_t tag[4]; uint8_t turn; } Set1;
typedef struct { uint32_t tag[16]; uint8_t turn, theirs; } Set2;
typedef struct { Set1 i[256], d[256]; uint32_t last_line, stream[4]; uint8_t turn; uint64_t cost; } Core;
static Core core[THREADS];
static Set2 l2[4096];
static uint32_t *count[2];
static uint32_t *list, listed;
static uint64_t base, size, mark_at, least = 10000;
static char out[256] = "frames";
static int who = -1;
static int only = -1;
static FILE *lines;

typedef struct { uint64_t pc; uint32_t lines; uint32_t line[40]; uint8_t in[40]; int mark; uint32_t entry, end, call; } Block;

typedef struct { uint32_t function; int parent, child, next; uint64_t cost, calls; } Node;
static Node *node;
static int nodes, room, at_node;
static struct { uint32_t back; int node; } stack[4096];
static int depth;
static uint32_t *entries, entry_count, last_end, last_call;
static char tree_file[256];
static uint64_t tree_after = 10, frame_number;
static int child_of(int parent, uint32_t function) {
    for (int k = node[parent].child; k; k = node[k].next) if (node[k].function == function) return k;
    if (nodes == room) node = realloc(node, (room *= 2) * sizeof *node);
    node[nodes] = (Node){function, parent, 0, node[parent].child, 0, 0};
    return node[parent].child = nodes++;
}
static int is_entry(uint32_t pc) {
    uint32_t a = 0, b = entry_count;
    while (a < b) { const uint32_t m = (a + b) / 2; if (entries[m] < pc) a = m + 1; else b = m; }
    return a < entry_count && entries[a] == pc;
}
static void follow(const Block *b) {
    if (!b->entry || !last_call)
        for (int k = depth; k-- && k >= depth - 200;)
            if (stack[k].back == (uint32_t)b->pc) { depth = k; at_node = k ? stack[k - 1].node : 0; break; }
    if (b->entry && (last_call || last_end) && depth < 4095) {
        at_node = child_of(at_node, (uint32_t)b->pc);
        if (frame_number >= tree_after) ++node[at_node].calls;
        stack[depth].back = last_call ? last_end : 0xFFFFFFFFu;
        stack[depth++].node = at_node;
    }
    last_end = b->end, last_call = b->call;
}

static inline int l1(Set1 *s, uint32_t line) {
    Set1 *e = &s[line & 255];
    const uint32_t t = line + 1;
    if (e->tag[0] == t || e->tag[1] == t || e->tag[2] == t || e->tag[3] == t) return 1;
    e->tag[e->turn++ & 3] = t;
    return 0;
}
static int split = 0;
static volatile int game = -1;
static inline int second(int code, uint32_t line) {
    Set2 *e = &l2[line & 4095];
    const uint32_t t = line + 1;
    for (int k = 0; k < 16; ++k) if (e->tag[k] == t) return 1;
    if (!split) e->tag[e->turn++ & 15] = t;
    else if (code) { e->tag[e->turn] = t; e->turn = (e->turn + 1) % split; }
    else { e->tag[split + e->theirs] = t; e->theirs = (e->theirs + 1) % (16 - split); }
    return 0;
}
static volatile char held;
static inline void hold(void) { if (who != game) while (__atomic_test_and_set(&held, __ATOMIC_ACQUIRE)) {} }
static inline void let_go(void) { if (who != game) __atomic_clear(&held, __ATOMIC_RELEASE); }
static inline void add(uint64_t at, uint32_t insns, uint32_t cost) {
    const uint32_t k = at < size ? at / 32 : 0;
    hold();
    if (!count[1][k] && !count[0][k] && listed < size / 32) list[listed++] = k;
    count[0][k] += insns;
    count[1][k] += cost;
    let_go();
}
static uint64_t parts[THREADS][6];
static void frame(unsigned int cpu) {
    static uint64_t number = 0, before[THREADS];
    if (game < 0) { game = cpu; if (who < 0) who = cpu; }
    fprintf(lines, "%" PRIu64, number);
    uint64_t mine = 0;
    for (int c = 0; c < THREADS; ++c) {
        const uint64_t now = core[c].cost;
        if (c == who) mine = now - before[c];
        fprintf(lines, " %.0f", (now - before[c]) / 10000.0);
        before[c] = now;
    }
    fprintf(lines, "\n");
    fflush(lines);
    hold();
    if (mine / 10000 >= least && number) {
        char name[300];
        snprintf(name, sizeof name, "%s.%" PRIu64 ".bin", out, number);
        FILE *f = fopen(name, "wb");
        for (uint32_t k = 0; k < listed; ++k) { const uint32_t e[3] = {list[k], count[0][list[k]], count[1][list[k]]}; fwrite(e, 4, 3, f); }
        fclose(f);
    }
    for (uint32_t k = 0; k < listed; ++k) count[0][list[k]] = count[1][list[k]] = 0;
    listed = 0;
    let_go();
    frame_number = ++number;
}
static void executed(unsigned int cpu, void *data) {
    const Block *b = data;
    if (b->mark) { frame(cpu); if (node && (int)cpu == who) follow(b); return; }
    if (cpu >= THREADS || game < 0) return;
    Core *const c = &core[cpu];
    if (node && (int)cpu == who) follow(b);
    const uint64_t cost_before = c->cost;
    for (uint32_t k = 0; k < b->lines; ++k) {
        const uint32_t line = b->line[k];
        uint32_t cost = b->in[k] * INSN, code = 0;
        int part = 0;
        parts[cpu][0] += cost;
        if (line != c->last_line) {
            c->last_line = line;
            if (!l1(c->i, line)) {
                const int near = second(1, line);
                cost += code = near ? CODE_L2 : CODE_MEMORY;
                parts[cpu][part = near ? 1 : 2] += code;
            }
        }
        c->cost += cost;
        if ((int)cpu == who) add((uint64_t)line * 32 - base, b->in[k], only < 0 ? cost : !only ? cost - code : only == part ? code : 0);
    }
    if (node && (int)cpu == who && frame_number >= tree_after) node[at_node].cost += c->cost - cost_before;
}
static void touched(unsigned int cpu, qemu_plugin_meminfo_t info, uint64_t vaddr, void *data) {
    if (cpu >= THREADS || game < 0) return;
    Core *const c = &core[cpu];
    const uint32_t bytes = 1u << qemu_plugin_mem_size_shift(info);
    for (uint32_t line = (uint32_t)vaddr >> 5; line <= ((uint32_t)vaddr + bytes - 1) >> 5; ++line) {
        if (l1(c->d, line)) continue;
        uint32_t cost = DATA_L2;
        int on = -1;
        for (int k = 0; k < 4; ++k) if (line == c->stream[k] + 1) on = k;
        if (!second(0, line)) cost = on < 0 ? READ : qemu_plugin_mem_is_store(info) ? WRITE_ON : READ_ON;
        parts[cpu][cost == DATA_L2 ? 3 : cost == READ ? 4 : 5] += cost;
        c->stream[on < 0 ? c->turn++ & 3 : on] = line;
        c->cost += cost;
        if ((int)cpu == who && (only < 0 || only == (cost == DATA_L2 ? 3 : cost == READ ? 4 : 5))) add((uint64_t)(uintptr_t)data - base, 0, cost);
        if (node && (int)cpu == who && frame_number >= tree_after) node[at_node].cost += cost;
    }
}
static void over(qemu_plugin_id_t id, void *p) {
    if (node) {
        FILE *f = fopen(tree_file, "w");
        fprintf(f, "%" PRIu64 "\n", frame_number - tree_after);
        for (int k = 0; k < nodes; ++k) fprintf(f, "%d %d %x %" PRIu64 " %" PRIu64 "\n", k, node[k].parent, node[k].function, node[k].calls, node[k].cost);
        fclose(f);
    }
    static const char *const names[6] = {"instructions", "code from L2", "code from memory", "data from L2", "data from memory", "data in a row"};
    for (int c = 0; c < THREADS; ++c) {
        fprintf(stderr, "[parts] thread %d, M cycles:", c);
        for (int k = 0; k < 6; ++k) fprintf(stderr, " %s %.1f,", names[k], parts[c][k] / 1e7);
        fprintf(stderr, "\n");
    }
}
static void translated(qemu_plugin_id_t id, struct qemu_plugin_tb *tb) {
    Block *b = g_new0(Block, 1);
    const size_t n = qemu_plugin_tb_n_insns(tb);
    b->pc = qemu_plugin_tb_vaddr(tb);
    b->mark = (b->pc & ~1ull) == mark_at;
    for (size_t k = 0; k < n; ++k) {
        struct qemu_plugin_insn *i = qemu_plugin_tb_get_insn(tb, k);
        const uint64_t pc = qemu_plugin_insn_vaddr(i);
        const uint32_t line = (uint32_t)(pc >> 5);
        if (!b->lines || b->line[b->lines - 1] != line) { if (b->lines < 40) b->line[b->lines++] = line; }
        ++b->in[b->lines - 1];
        if (node && k + 1 == n) {
            uint16_t w[2] = {0, 0};
            const size_t bytes = qemu_plugin_insn_size(i);
            memcpy(w, qemu_plugin_insn_data(i), bytes < 4 ? bytes : 4);
            b->end = (uint32_t)(pc + bytes);
            b->call = bytes == 4 ? (w[0] & 0xF800) == 0xF000 && (w[1] & 0xC000) == 0xC000 : (w[0] & 0xFF87) == 0x4780;
            b->entry = is_entry((uint32_t)b->pc);
        }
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
        if (!strcmp(argv[k], "mark")) mark_at = strtoull(eq, 0, 0) & ~1ull;
        if (!strcmp(argv[k], "split")) split = atoi(eq);
        if (!strcmp(argv[k], "who")) who = atoi(eq);
        if (!strcmp(argv[k], "only")) only = atoi(eq);
        if (!strcmp(argv[k], "least")) least = strtoull(eq, 0, 0);
        if (!strcmp(argv[k], "out")) snprintf(out, sizeof out, "%s", eq);
        if (!strcmp(argv[k], "after")) tree_after = strtoull(eq, 0, 0);
        if (!strcmp(argv[k], "tree")) {
            snprintf(tree_file, sizeof tree_file, "%s", eq);
            node = calloc(room = 1 << 16, sizeof *node);
            nodes = 1;
        }
        if (!strcmp(argv[k], "entries")) {
            FILE *f = fopen(eq, "r");
            unsigned a;
            entries = malloc(4 << 20);
            while (f && fscanf(f, "%x", &a) == 1) entries[entry_count++] = a;
            if (f) fclose(f);
        }
    }
    for (int c = 0; c < 2; ++c) count[c] = calloc(size / 32 + 1, 4);
    list = malloc(size / 8 + 4);
    char name[300];
    snprintf(name, sizeof name, "%s.txt", out);
    lines = fopen(name, "w");
    qemu_plugin_register_vcpu_tb_trans_cb(id, translated);
    qemu_plugin_register_atexit_cb(id, over, NULL);
    return 0;
}
