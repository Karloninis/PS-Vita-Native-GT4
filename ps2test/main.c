#include "ps2test.h"
#include "vu_code.h"

int vblank_sema;
extern int vblank_handler(int);

#define R32(a) (*(volatile u32 *)(a))
#define R64(a) (*(volatile u64 *)(a))

static int sys2(int n, u32 a, u32 b) { register int v __asm__("$2"); register int nn __asm__("$3") = n; register u32 a0 __asm__("$4") = a; register u32 a1 __asm__("$5") = b;
    __asm__ volatile("syscall" : "=r"(v), "+r"(nn), "+r"(a0), "+r"(a1) :: "$6", "$7", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "memory"); return v; }
static int sys3(int n, u32 a, u32 b, u32 c) { register int v __asm__("$2"); register int nn __asm__("$3") = n; register u32 a0 __asm__("$4") = a; register u32 a1 __asm__("$5") = b; register u32 a2 __asm__("$6") = c;
    __asm__ volatile("syscall" : "=r"(v), "+r"(nn), "+r"(a0), "+r"(a1), "+r"(a2) :: "$7", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "memory"); return v; }

#define SCREEN_W 640
#define SCREEN_H 448
#define FB0 0
#define FB1 140
#define ZB 280

static u64 list[2][24 * 1024] ALIGN16;
static u64 env[2][64] ALIGN16;
static M4 view_proj, proj;

static void vblank_forget(void) { while (sys2(0x45, (u32)vblank_sema, 0) >= 0) { } }
static void vblank_wait(void) { vblank_forget(); sys2(0x44, (u32)vblank_sema, 0); }

static void dma_wait(u32 chcr) { while (R32(chcr) & 0x100) { } }

static void gs_init(void) {
    sys3(2, 1, 2, 0);
    R64(0x12000000) = 0x66;
    R64(0x12000020) = 1;
    R64(0x120000E0) = 0;
    const u64 display = 636ull | 50ull << 12 | 3ull << 23 | 2559ull << 32 | 447ull << 44;
    R64(0x12000080) = display; R64(0x120000A0) = display;
    R64(0x12000070) = (u64)FB1 | 10ull << 9; R64(0x12000090) = (u64)FB1 | 10ull << 9;
    R32(0x1000E000) = 1;
}

static u32 build_env(int b, u32 sky) {
    u64 *p = env[b];
    const u64 fb = b ? FB1 : FB0;
    const u64 ox = (2048 - SCREEN_W / 2) * 16, oy = (2048 - SCREEN_H / 2) * 16;
    u64 *tag = p; p += 2;
    *p++ = fb | 10ull << 16; *p++ = 0x4C;
    *p++ = (u64)ZB | 1ull << 24; *p++ = 0x4E;
    *p++ = ox | oy << 32; *p++ = 0x18;
    *p++ = (u64)(SCREEN_W - 1) << 16 | (u64)(SCREEN_H - 1) << 48; *p++ = 0x40;
    *p++ = 1; *p++ = 0x1A; *p++ = 1; *p++ = 0x46; *p++ = 0; *p++ = 0x45;
    *p++ = 0x30000; *p++ = 0x47;
    *p++ = 6 | 8; *p++ = 0x00;
    *p++ = sky; *p++ = 0x01;
    *p++ = ox | oy << 16; *p++ = 0x05;
    *p++ = (ox + SCREEN_W * 16) | (oy + 224 * 16) << 16; *p++ = 0x05;
    *p++ = 0x0060584Full; *p++ = 0x01;
    *p++ = ox | (oy + 224 * 16) << 16; *p++ = 0x05;
    *p++ = (ox + SCREEN_W * 16) | (oy + SCREEN_H * 16) << 16; *p++ = 0x05;
    *p++ = 0x50000; *p++ = 0x47;
    const u32 n = (u32)(p - tag) / 2 - 1;
    tag[0] = n | 1ull << 15 | 1ull << 60; tag[1] = 0xE;
    return n + 1;
}

static void set_camera(u32 view, u32 t) {
    const struct Car *c = &cars[0];
    V4 eye, at, f, r, u;
    const float a = (float)t * 0.012f;
    at.x = c->pos.x; at.y = c->pos.y + 0.5f; at.z = c->pos.z;
    if (view == 1) { eye.x = c->pos.x - c->fwd.x * 7.0f; eye.y = c->pos.y + 2.2f; eye.z = c->pos.z - c->fwd.z * 7.0f; at.x += c->fwd.x * 4.0f; at.z += c->fwd.z * 4.0f; }
    else if (view == 2) { eye.x = 70.0f * f_cos(a * 0.3f); eye.y = 46.0f; eye.z = 66.0f * f_sin(a * 0.3f); at.x = at.y = at.z = 0.0f; }
    else { eye.x = c->pos.x + 6.6f * f_cos(a); eye.y = c->pos.y + 2.3f + f_sin(a * 0.7f); eye.z = c->pos.z + 6.6f * f_sin(a); }
    f.x = at.x - eye.x; f.y = at.y - eye.y; f.z = at.z - eye.z;
    float l = 1.0f / f_sqrt(f.x * f.x + f.y * f.y + f.z * f.z); f.x *= l; f.y *= l; f.z *= l;
    r.x = f.z; r.y = 0.0f; r.z = -f.x; l = 1.0f / f_sqrt(r.x * r.x + r.z * r.z); r.x *= l; r.z *= l;
    u.x = f.y * r.z; u.y = f.z * r.x - f.x * r.z; u.z = -f.y * r.x;
    M4 v;
    v.c[0].x = r.x; v.c[0].y = u.x; v.c[0].z = f.x; v.c[0].w = 0.0f;
    v.c[1].x = r.y; v.c[1].y = u.y; v.c[1].z = f.y; v.c[1].w = 0.0f;
    v.c[2].x = r.z; v.c[2].y = u.z; v.c[2].z = f.z; v.c[2].w = 0.0f;
    v.c[3].x = -(r.x * eye.x + r.y * eye.y + r.z * eye.z); v.c[3].y = -(u.x * eye.x + u.y * eye.y + u.z * eye.z); v.c[3].z = -(f.x * eye.x + f.y * eye.y + f.z * eye.z); v.c[3].w = 1.0f;
    m4_mul(&view_proj, &proj, &v);
}

static void init_proj(void) {
    const float n = 0.6f, fr = 400.0f, fx = 1.35f, fy = 1.35f * 640.0f / 448.0f * (448.0f / 480.0f);
    proj.c[0].x = fx; proj.c[0].y = proj.c[0].z = proj.c[0].w = 0.0f;
    proj.c[1].y = -fy; proj.c[1].x = proj.c[1].z = proj.c[1].w = 0.0f;
    proj.c[2].z = -(fr + n) / (fr - n); proj.c[2].w = 1.0f; proj.c[2].x = proj.c[2].y = 0.0f;
    proj.c[3].z = 2.0f * fr * n / (fr - n); proj.c[3].x = proj.c[3].y = proj.c[3].w = 0.0f;
}

static void set4(float *f, float x, float y, float z, float w) { f[0] = x; f[1] = y; f[2] = z; f[3] = w; }

static u64 *object(u64 *p, const M4 *m, const V4 *paint, const struct Strip *s, int count, u32 *verts) {
    M4 mvp;
    m4_mul(&mvp, &view_proj, m);
    *p++ = 1ull << 28 | 18; *p++ = 0x01000404ull | (u64)(0x6C000000u | 18u << 16) << 32;
    V4 *q = (V4 *)p;
    q[0] = mvp.c[0]; q[1] = mvp.c[1]; q[2] = mvp.c[2]; q[3] = mvp.c[3];
    set4(&q[4].x, 320.0f, 224.0f, 8300000.0f, 0.0f);
    set4(&q[5].x, 2048.0f, 2048.0f, 8350000.0f, 0.0f);
    static const float sun[3][3] = { { 0.45f, 0.80f, 0.35f }, { -0.60f, 0.30f, -0.74f }, { 0.0f, -1.0f, 0.0f } };
    const V4 *c = m->c;
    for (int k = 0; k < 3; ++k) {
        float d[3];
        for (int i = 0; i < 3; ++i) d[i] = (sun[i][0] * (&c[k].x)[0] + sun[i][1] * (&c[k].x)[1] + sun[i][2] * (&c[k].x)[2]) * (1.0f / 127.0f);
        set4(&q[6 + k].x, d[0], d[1], d[2], 0.0f);
    }
    const float px = paint->x * (1.0f / 255.0f), py = paint->y * (1.0f / 255.0f), pz = paint->z * (1.0f / 255.0f);
    set4(&q[9].x, 200.0f * px, 192.0f * py, 172.0f * pz, 0.0f);
    set4(&q[10].x, 46.0f * px, 62.0f * py, 92.0f * pz, 0.0f);
    set4(&q[11].x, 22.0f * px, 26.0f * py, 18.0f * pz, 0.0f);
    set4(&q[12].x, 58.0f * px, 64.0f * py, 78.0f * pz, 0.0f);
    u64 *t = (u64 *)&q[13];
    t[0] = 1ull << 46 | (u64)(4 | 8) << 47 | 3ull << 60; t[1] = 0x412;
    set4(&q[14].x, 255.0f, 255.0f, 255.0f, 128.0f);
    set4(&q[15].x, 0.5f / 127.0f, 0.5f / 127.0f, 0.0f, 0.0f);
    set4(&q[16].x, 0.5f, 0.5f, 1.0f, 0.0f);
    set4(&q[17].x, 0.45f, 0.45f, 1.0f, 0.0f);
    p += 36;
    u32 v = 0;
    for (int i = 0; i < count; ++i) {
        *p++ = 3ull << 28 | s[i].qwc | (u64)s[i].addr << 32; *p++ = 0;
        v += s[i].vertices;
    }
    *verts += v;
    return p;
}

static int visible(const V4 *centre, float radius) {
    V4 p = { centre->x, centre->y, centre->z, 1.0f }, o;
    m4_apply(&o, &view_proj, &p);
    const float m = radius * 1.8f;
    return o.w > -radius && o.x < o.w + m && o.x > -o.w - m && o.y < o.w + m && o.y > -o.w - m;
}

static const V4 paints[8] = {
    { 0.86f, 0.10f, 0.08f, 1 }, { 0.10f, 0.28f, 0.86f, 1 }, { 0.96f, 0.80f, 0.10f, 1 }, { 0.90f, 0.91f, 0.94f, 1 },
    { 0.12f, 0.55f, 0.28f, 1 }, { 0.95f, 0.45f, 0.08f, 1 }, { 0.20f, 0.21f, 0.25f, 1 }, { 0.45f, 0.72f, 0.95f, 1 } };

static u32 build_scene(int b, int count, u32 *verts, u32 *strips) {
    u64 *p = list[b];
    *p++ = 1ull << 28; *p++ = 0x03000012ull | 0x020001F0ull << 32;
    M4 world;
    static const V4 white = { 1.0f, 1.0f, 1.0f, 1.0f };
    memset(&world, 0, sizeof world); world.c[0].x = world.c[1].y = world.c[2].z = world.c[3].w = 1.0f;
    *verts = 0; *strips = (u32)track_strip_count;
    p = object(p, &world, &white, track_strips, track_strip_count, verts);
    for (int i = 0; i < count; ++i) {
        if (!visible(&cars[i].pos, 2.6f)) continue;
        car_matrix(&world, &cars[i]);
        p = object(p, &world, &paints[i & 7], car_strips, car_body_strips, verts);
        p = object(p, &world, &white, car_strips + car_body_strips, car_strip_count - car_body_strips, verts);
        *strips += (u32)car_strip_count;
    }
    *p++ = 7ull << 28; *p++ = 0;
    return (u32)((u8 *)p - (u8 *)list[b]);
}

static NOINLINE u32 matrix_run(u32 seed) {
    static M4 bones[64], out[64];
    static V4 points[256], moved[256];
    u32 hits = 0;
    const float a = (float)(seed & 1023) * 0.01f;
    for (int i = 0; i < 64; ++i) {
        const float s = f_sin(a + (float)i), c = f_cos(a + (float)i);
        memset(&bones[i], 0, sizeof bones[i]);
        bones[i].c[0].x = c; bones[i].c[0].z = -s; bones[i].c[1].y = 1.0f; bones[i].c[2].x = s; bones[i].c[2].z = c;
        bones[i].c[3].x = (float)i; bones[i].c[3].y = s; bones[i].c[3].z = c; bones[i].c[3].w = 1.0f;
    }
    for (int i = 0; i < 64; ++i) m4_mul(&out[i], i ? &out[(i - 1) >> 1] : &view_proj, &bones[i]);
    for (int i = 0; i < 256; ++i) { points[i].x = (float)(i & 15) - 8.0f; points[i].y = (float)(i >> 4) - 8.0f; points[i].z = (float)i * 0.1f; points[i].w = 1.0f; }
    for (int r = 0; r < 4; ++r) {
        for (int i = 0; i < 256; ++i) m4_apply(&moved[i], &out[(i + r) & 63], &points[i]);
        for (int i = 0; i < 256; ++i) hits += visible(&moved[i], 1.0f);
    }
    u32 h = hits * 16777619u;
    const u32 *w = (const u32 *)moved;
    for (int i = 0; i < 1024; i += 5) h = (h ^ w[i]) * 16777619u;
    return h;
}

static void send_vif1(u32 addr, u32 qwc) {
    R32(0x10009010) = addr; R32(0x10009020) = qwc; R32(0x10009000) = 0x101;
    dma_wait(0x10009000);
}

static void upload_vu(void) {
    static u32 pkt[4 + VU_PAIRS * 2 + 8] ALIGN16;
    u32 *p = pkt;
    *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 0x4A000000 | (VU_PAIRS & 0xFF) << 16;
    for (int i = 0; i < VU_PAIRS * 2; ++i) *p++ = vu_code[i];
    while ((u32)(p - pkt) & 3) *p++ = 0;
    send_vif1((u32)pkt, (u32)(p - pkt) >> 2);
}

int main(void) {
    MB.ready = 0; MB.frame = 0; MB.iterations = 0;
    for (int i = 0; i < MODE_COUNT; ++i) MB.checksum[i] = 0;
    static u32 sema[6] = { 0, 1, 0, 0, 0, 0 };
    vblank_sema = sys2(0x40, (u32)sema, 0);
    sys3(0x10, 2, (u32)vblank_handler, 0);
    sys2(0x14, 2, 0);
    gs_init();
    init_proj();
    physics_reset();
    model_build();
    upload_vu();
    set_camera(0, 0);
    u32 frame = 0, tick = 0, last_mode = 0xFFFFFFFFu, last_run = 0;
    MB.ready = 1;
    for (;;) {
        const u32 mode = MB.mode;
        if (mode != last_mode || MB.run != last_run) {
            last_mode = mode; last_run = MB.run;
            physics_reset(); logic_reset(); tick = 0;
            proj.c[0].x = MB.wide ? 1.0125f : 1.35f;
            set_camera(0, 0);
            MB.iterations = 0; MB.frame = 0;
            for (int i = 0; i < MODE_COUNT; ++i) MB.checksum[i] = 0;
            MB.started = last_run;
        }
        const u32 seed = MB.iterations;
        if (mode != MODE_SCENE) {
            if (MB.limit && seed >= MB.limit) { vblank_wait(); continue; }
            u32 h = MB.checksum[mode % MODE_COUNT];
            switch (mode) {
            case MODE_LOGIC: h = h * 31u + logic_run(seed); break;
            case MODE_PHYSICS: physics_step(6, 1.0f / 60.0f); h = physics_checksum(6); break;
            case MODE_MATRIX: h = h * 31u + matrix_run(seed); break;
            default: { u32 v, s; h = h * 31u + build_scene(0, 12, &v, &s) + v; break; }
            }
            MB.checksum[mode % MODE_COUNT] = h;
            MB.iterations = seed + 1;
            continue;
        }
        u32 count = MB.cars, v = 0, s = 0;
        if (count > MAX_CARS) count = MAX_CARS;
        const int b = (int)(frame & 1);
        if (!MB.freeze) { physics_step((int)count, 1.0f / 60.0f); ++tick; }
        set_camera(MB.view, tick);
        build_scene(b, (int)count, &v, &s);
        const u32 n = build_env(b, 0x00E0B070);
        vblank_wait();
        R64(0x12000090) = (u64)(b ? FB0 : FB1) | 10ull << 9;
        dma_wait(0x1000A000);
        R32(0x1000A010) = (u32)env[b]; R32(0x1000A020) = n; R32(0x1000A000) = 0x101;
        dma_wait(0x1000A000);
        R32(0x10009030) = (u32)list[b]; R32(0x10009020) = 0; R32(0x10009000) = 0x145;
        dma_wait(0x10009000);
        MB.checksum[MODE_SCENE] = physics_checksum((int)count);
        MB.vertices = v; MB.strips = s;
        ++frame; MB.frame = MB.frame + 1;
    }
}
