#include "ps2test.h"
#include "vu_code.h"

#define RING 24
#define STATIONS 40
#define MAX_CAR_STRIPS 80
#define TRACK_N 60
struct Strip car_strips[MAX_CAR_STRIPS], track_strips[TRACK_N * 2];
int car_strip_count, car_body_strips, track_strip_count;

static u8 pool[3 * 1024 * 1024] ALIGN16;
static u32 pool_used;

struct Vtx { float x, y, z; s8 nx, ny, nz; u8 r, g, b; };
static struct Vtx tmp[96];

static void emit(struct Strip *s, const struct Vtx *v, int n) {
    u32 *w = (u32 *)(pool + pool_used), *start = w;
    *w++ = 0x01000404;
    *w++ = 0x6C008000 | 1u << 16;
    *w++ = (u32)n; *w++ = 0; *w++ = 0; *w++ = 0;
    *w++ = 0x01000103;
    *w++ = 0x68008000 | (u32)n << 16 | 1;
    for (int i = 0; i < n; ++i) { float *f = (float *)w; f[0] = v[i].x; f[1] = v[i].y; f[2] = v[i].z; w += 3; }
    *w++ = 0x6A008000 | (u32)n << 16 | 2;
    u8 *b = (u8 *)w;
    for (int i = 0; i < n; ++i) { *b++ = (u8)v[i].nx; *b++ = (u8)v[i].ny; *b++ = (u8)v[i].nz; }
    while ((u32)b & 3) *b++ = 0;
    w = (u32 *)b;
    *w++ = 0x6E00C000 | (u32)n << 16 | 3;
    b = (u8 *)w;
    for (int i = 0; i < n; ++i) { *b++ = v[i].r; *b++ = v[i].g; *b++ = v[i].b; *b++ = 0; }
    w = (u32 *)b;
    *w++ = 0x14000000;
    while ((u32)w & 15) *w++ = 0;
    s->addr = (u32)start; s->qwc = (u16)((u32)(w - start) >> 2); s->vertices = (u16)n;
    pool_used += (u32)(w - start) * 4;
}

static float blend(const float *t, int n, float v) {
    float p = v * (float)(n - 1); s32 i = (s32)p;
    if (i >= n - 1) return t[n - 1];
    float f = p - (float)i; f = f * f * (3.0f - 2.0f * f);
    return t[i] + (t[i + 1] - t[i]) * f;
}

static V4 hull[STATIONS][RING + 1];
static u8 glass[STATIONS][RING + 1];

static void body(void) {
    static const float width[9] = { 0.62f, 0.82f, 0.90f, 0.92f, 0.93f, 0.94f, 0.94f, 0.90f, 0.74f };
    static const float roof[12] = { 0.42f, 0.62f, 0.70f, 0.76f, 0.82f, 1.16f, 1.30f, 1.31f, 1.24f, 0.98f, 0.92f, 0.78f };
    static const float floor_[5] = { 0.30f, 0.16f, 0.14f, 0.16f, 0.32f };
    for (int i = 0; i < STATIONS; ++i) {
        const float v = (float)i / (float)(STATIONS - 1), z = 2.15f - 4.3f * v;
        const float hw = blend(width, 9, v), top = blend(roof, 12, v), low = blend(floor_, 5, v), belt = low + 0.48f;
        for (int k = 0; k <= RING; ++k) {
            const float a = (float)k * (6.2831853f / RING);
            float c = f_cos(a), s = f_sin(a);
            float sx = c < 0.0f ? -f_sqrt(f_sqrt(-c * c * -1.0f) * f_abs(c)) : f_sqrt(f_abs(c) * f_sqrt(f_abs(c)));
            float y, x = hw * sx;
            if (s >= 0.0f) {
                y = belt + (top - belt) * f_sqrt(s);
                const float rise = (y - belt) / (top - belt + 0.001f);
                if (top > 0.95f) x *= 1.0f - 0.26f * rise * rise;
                const int pillar = v > 0.590f && v < 0.625f, screen = (v > 0.375f && v < 0.520f) || (v > 0.735f && v < 0.815f);
                glass[i][k] = screen ? rise > 0.45f && f_abs(x) < hw * 0.80f : (v > 0.43f && v < 0.78f && rise > 0.38f && rise < 0.90f && !pillar);
            } else { y = belt + (belt - low) * -f_sqrt(-s); x *= 1.0f - 0.08f * (belt - y); glass[i][k] = 0; }
            hull[i][k].x = x; hull[i][k].y = y - 0.55f; hull[i][k].z = z; hull[i][k].w = 1.0f;
        }
    }
    for (int i = 0; i < STATIONS - 1; ++i) {
        int n = 0;
        for (int k = 0; k <= RING; ++k)
            for (int e = 0; e < 2; ++e) {
                const int q = i + e, qa = q > 0 ? q - 1 : q, qb = q < STATIONS - 1 ? q + 1 : q, ka = k > 0 ? k - 1 : RING - 1, kb = k < RING ? k + 1 : 1;
                const V4 *p = &hull[q][k];
                float ux = hull[q][kb].x - hull[q][ka].x, uy = hull[q][kb].y - hull[q][ka].y, uz = hull[q][kb].z - hull[q][ka].z;
                float wx = hull[qa][k].x - hull[qb][k].x, wy = hull[qa][k].y - hull[qb][k].y, wz = hull[qa][k].z - hull[qb][k].z;
                float nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
                float l = 127.0f / f_sqrt(nx * nx + ny * ny + nz * nz + 1e-9f);
                struct Vtx *o = &tmp[n++];
                o->x = p->x; o->y = p->y; o->z = p->z;
                o->nx = (s8)(s32)(nx * l); o->ny = (s8)(s32)(ny * l); o->nz = (s8)(s32)(nz * l);
                const int low = p->y < -0.30f, lamp = (q == 1 || q == STATIONS - 2) && p->y > -0.12f && p->y < 0.10f && f_abs(p->x) > 0.42f;
                if (lamp) { o->r = 255; o->g = q < 5 ? 250 : 40; o->b = q < 5 ? 225 : 30; }
                else if (glass[q][k]) { o->r = 26; o->g = 32; o->b = 44; }
                else if (low) { o->r = 34; o->g = 34; o->b = 38; }
                else { o->r = 255; o->g = 255; o->b = 255; }
            }
        emit(&car_strips[car_strip_count++], tmp, n);
    }
}

static void wheel(float cx, float cz) {
    const float cy = 0.31f - 0.55f, r = 0.31f, hw = 0.11f;
    static const float ring_r[5] = { 0.05f, 0.62f, 1.0f, 1.0f, 0.05f };
    static const float ring_x[5] = { 0.75f, 0.95f, 1.0f, -1.0f, -0.9f };
    for (int b = 0; b < 4; ++b) {
        int n = 0;
        for (int k = 0; k <= 16; ++k)
            for (int e = 0; e < 2; ++e) {
                const float a = (float)k * (6.2831853f / 16.0f), c = f_cos(a), s = f_sin(a), side = cx > 0.0f ? 1.0f : -1.0f;
                struct Vtx *o = &tmp[n++];
                o->x = cx + side * hw * ring_x[b + e]; o->y = cy + r * ring_r[b + e] * s; o->z = cz + r * ring_r[b + e] * c;
                if (b == 2) { o->nx = 0; o->ny = (s8)(s32)(s * 120.0f); o->nz = (s8)(s32)(c * 120.0f); }
                else { o->nx = (s8)(s32)((b == 3 ? -110.0f : 110.0f) * side); o->ny = (s8)(s32)(s * 40.0f); o->nz = (s8)(s32)(c * 40.0f); }
                const int rim = b == 0 || (b == 1 && e == 0);
                const int spoke = (k / 2) & 1;
                o->r = o->g = o->b = rim ? (spoke ? 205 : 120) : 30;
            }
        emit(&car_strips[car_strip_count++], tmp, n);
    }
}

static void track(void) {
    for (int half = 0; half < TRACK_N * 2; ++half) {
        const int i = half >> 1, first = (half & 1) * (TRACK_N / 2);
        int n = 0;
        for (int k = first; k <= first + TRACK_N / 2; ++k)
            for (int e = 0; e < 2; ++e) {
                const float x = ((float)(i + e) - TRACK_N * 0.5f) * 3.7f, z = ((float)k - TRACK_N * 0.5f) * 3.0f;
                float px = x / 70.0f, pz = z / 48.0f, r = f_sqrt(px * px + pz * pz) + 1e-6f;
                float s = pz / r, s3 = 3.0f * s - 4.0f * s * s * s;
                float d = f_abs(r - (1.0f + 0.22f * s3)) * 56.0f;
                struct Vtx *o = &tmp[n++];
                o->x = x; o->y = track_height(x, z); o->z = z; o->nx = 0; o->ny = 127; o->nz = 0;
                if (d < 7.5f) { o->r = 92; o->g = 94; o->b = 100; }
                else if (d < 10.0f) { o->r = 196; o->g = (i + k) & 1 ? 70 : 190; o->b = (i + k) & 1 ? 62 : 186; }
                else { int c = (i * 7 + k * 13) & 15; o->r = (u8)(58 + c); o->g = (u8)(112 + c * 2); o->b = (u8)(50 + c); }
            }
        emit(&track_strips[track_strip_count++], tmp, n);
    }
}

void model_build(void) {
    body();
    car_body_strips = car_strip_count;
    wheel(-0.80f, 1.32f); wheel(0.80f, 1.32f); wheel(-0.80f, -1.28f); wheel(0.80f, -1.28f);
    track();
}
