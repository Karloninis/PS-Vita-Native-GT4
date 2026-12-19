#include "ps2test.h"

struct Object { struct Object *next; u32 (*update)(struct Object *, u32); s32 x, y, state, timer; u32 id, flags; };
#define OBJECTS 384
static struct Object objects[OBJECTS];
static struct Object *head;
static u32 keys[512], order[512];
static u32 buckets[256], chain[512];
static u8 packed[4096], unpacked[16384];
static u32 packed_size;

static u32 rnd(u32 *s) { u32 x = *s; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return *s = x; }

static NOINLINE u32 up_walk(struct Object *o, u32 t) {
    o->x += (s32)((o->flags >> 4) & 7) - 3; o->y += (s32)((o->flags >> 8) & 7) - 3;
    if (o->x > 4000 || o->x < -4000) o->flags ^= 0x70;
    return (u32)(o->x * 31 + o->y) ^ t;
}
static NOINLINE u32 up_timer(struct Object *o, u32 t) {
    if (--o->timer <= 0) { o->timer = 20 + (s32)(o->id & 31); o->state = (o->state + 1) & 3; }
    switch (o->state) {
    case 0: o->x += 2; break;
    case 1: o->y += 3; break;
    case 2: o->x -= o->y >> 4; break;
    default: o->y -= o->x >> 4; break;
    }
    return (u32)(o->state << 16) + (u32)o->x + t;
}
static NOINLINE u32 up_find(struct Object *o, u32 t) {
    const struct Object *p = o->next ? o->next : head;
    u32 best = 0xFFFFFFFFu, id = 0;
    for (int i = 0; i < 12; ++i) {
        s32 dx = p->x - o->x, dy = p->y - o->y;
        u32 d = (u32)(dx < 0 ? -dx : dx) + (u32)(dy < 0 ? -dy : dy);
        if (d < best) { best = d; id = p->id; }
        p = p->next ? p->next : head;
    }
    o->flags = (o->flags & 0xFFFFu) | id << 16;
    return best ^ t;
}

enum { PUSH, ADD, SUB, MUL, LOAD, STORE, JNZ, LESS, AND, SHR, END };
static const u8 script[] = {
    PUSH, 40, STORE, 0, PUSH, 1, STORE, 1,
    LOAD, 1, PUSH, 13, MUL, LOAD, 0, ADD, STORE, 1,
    LOAD, 2, LOAD, 1, PUSH, 7, AND, ADD, STORE, 2,
    LOAD, 1, PUSH, 3, SHR, LOAD, 2, LESS, STORE, 3,
    LOAD, 4, LOAD, 3, ADD, STORE, 4,
    LOAD, 0, PUSH, 1, SUB, STORE, 0,
    LOAD, 0, JNZ, 8, END
};
static NOINLINE u32 run_script(u32 seed) {
    s32 stack[16], vars[8];
    for (int i = 0; i < 8; ++i) vars[i] = (s32)(seed >> i & 15);
    const u8 *pc = script;
    s32 *sp = stack;
    for (;;) {
        switch (*pc++) {
        case PUSH: *sp++ = *pc++; break;
        case ADD: --sp; sp[-1] += sp[0]; break;
        case SUB: --sp; sp[-1] -= sp[0]; break;
        case MUL: --sp; sp[-1] *= sp[0]; break;
        case LOAD: *sp++ = vars[*pc++ & 7]; break;
        case STORE: vars[*pc++ & 7] = *--sp; break;
        case JNZ: if (*--sp) pc = script + *pc; else ++pc; break;
        case LESS: --sp; sp[-1] = sp[-1] < sp[0]; break;
        case AND: --sp; sp[-1] &= sp[0]; break;
        case SHR: --sp; sp[-1] = (s32)((u32)sp[-1] >> (sp[0] & 31)); break;
        default: return (u32)(vars[1] ^ vars[2] * 3 ^ vars[4] << 8);
        }
    }
}

static void sort(s32 lo, s32 hi) {
    while (lo < hi) {
        u32 pivot = keys[order[(lo + hi) >> 1]];
        s32 i = lo, j = hi;
        while (i <= j) {
            while (keys[order[i]] < pivot) ++i;
            while (keys[order[j]] > pivot) --j;
            if (i <= j) { u32 t = order[i]; order[i] = order[j]; order[j] = t; ++i; --j; }
        }
        if (j - lo < hi - i) { sort(lo, j); lo = i; } else { sort(i, hi); hi = j; }
    }
}

static void pack_source(void) {
    u32 s = 12345, out = 0, made = 0;
    while (made < sizeof unpacked - 256 && out < sizeof packed - 32) {
        u32 flags_at = out++, flags = 0;
        for (int b = 0; b < 8; ++b) {
            u32 r = rnd(&s);
            if (made > 64 && (r & 3)) { u32 len = 3 + (r >> 8 & 15), off = 1 + (r >> 12 & 63); packed[out++] = (u8)off; packed[out++] = (u8)len; flags |= 1u << b; made += len; }
            else { packed[out++] = (u8)(r >> 16); ++made; }
        }
        packed[flags_at] = (u8)flags;
    }
    packed_size = out;
}
static NOINLINE u32 unpack(void) {
    const u8 *p = packed, *end = packed + packed_size;
    u8 *o = unpacked;
    while (p < end) {
        u32 flags = *p++;
        for (int b = 0; b < 8; ++b, flags >>= 1) {
            if (flags & 1) { const u8 *f = o - p[0]; u32 n = p[1]; p += 2; do { *o++ = *f++; __asm__ volatile("" ::: "memory"); } while (--n); }
            else *o++ = *p++;
        }
    }
    return (u32)(o - unpacked);
}

static int ready;
static void setup(void) {
    static u32 (*const kind[3])(struct Object *, u32) = { up_walk, up_timer, up_find };
    u32 s = 99;
    head = 0;
    for (int i = 0; i < OBJECTS; ++i) {
        struct Object *o = &objects[(i * 173) % OBJECTS];
        o->update = kind[rnd(&s) % 3]; o->x = (s32)(rnd(&s) & 2047) - 1024; o->y = (s32)(rnd(&s) & 2047) - 1024;
        o->state = (s32)(s >> 9 & 3); o->timer = (s32)(s >> 3 & 31); o->id = (u32)i; o->flags = rnd(&s); o->next = head; head = o;
    }
    for (int i = 0; i < 512; ++i) keys[i] = rnd(&s);
    pack_source();
    ready = 1;
}

void logic_reset(void) { ready = 0; }

NOINLINE u32 logic_run(u32 seed) {
    if (!ready) setup();
    u32 h = seed * 2654435761u + 7u;
    for (struct Object *o = head; o; o = o->next) h = o->update(o, h);
    for (int i = 0; i < 12; ++i) h ^= run_script(h + (u32)i);
    for (int i = 0; i < 512; ++i) { order[i] = (u32)i; keys[i] = keys[i] * 1664525u + 1013904223u; }
    sort(0, 511);
    for (int i = 0; i < 256; ++i) buckets[i] = 0;
    for (int i = 0; i < 512; ++i) { u32 b = keys[i] >> 24; chain[i] = buckets[b]; buckets[b] = (u32)i + 1; }
    for (int i = 0; i < 512; ++i) for (u32 e = buckets[order[i] & 255]; e; e = chain[e - 1]) h = (h ^ keys[e - 1]) * 16777619u;
    h ^= unpack();
    const u64 *w = (const u64 *)unpacked; u64 acc = h;
    for (int i = 0; i < 512; ++i) acc = (acc << 7 | acc >> 57) ^ (w[i] + (u64)i);
    return (u32)acc ^ (u32)(acc >> 32);
}
