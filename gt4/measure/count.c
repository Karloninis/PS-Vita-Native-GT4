#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qemu-plugin.h"
QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
typedef struct { uint64_t pc, n, hits; } Block;
static GHashTable *blocks;
static GMutex lock;
static void run(unsigned int cpu, void *u) { __atomic_fetch_add(&((Block *)u)->hits, 1, __ATOMIC_RELAXED); }
static void tb(qemu_plugin_id_t id, struct qemu_plugin_tb *t) {
    uint64_t pc = qemu_plugin_tb_vaddr(t), n = qemu_plugin_tb_n_insns(t), k = pc ^ (n << 40);
    g_mutex_lock(&lock);
    Block *b = g_hash_table_lookup(blocks, (void *)k);
    if (!b) { b = calloc(1, sizeof *b); b->pc = pc; b->n = n; g_hash_table_insert(blocks, (void *)k, b); }
    g_mutex_unlock(&lock);
    qemu_plugin_register_vcpu_tb_exec_cb(t, run, QEMU_PLUGIN_CB_NO_REGS, b);
}
static void done(qemu_plugin_id_t id, void *p) {
    const char *path = getenv("COUNT_OUT");
    FILE *f = fopen(path ? path : "/tmp/count.txt", "w");
    GHashTableIter it; void *k, *v;
    g_hash_table_iter_init(&it, blocks);
    while (g_hash_table_iter_next(&it, &k, &v)) { Block *b = v; fprintf(f, "%" PRIx64 " %" PRIu64 " %" PRIu64 "\n", b->pc, b->n, b->hits); }
    fclose(f);
}
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv) {
    blocks = g_hash_table_new(NULL, g_direct_equal);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb);
    qemu_plugin_register_atexit_cb(id, done, NULL);
    return 0;
}
