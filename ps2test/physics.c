#include "ps2test.h"

struct Car cars[MAX_CARS];

#define NODES 64
static V4 path[NODES];
static float tyre_curve[33];
static float torque_curve[17];
static const float gear_ratio[6] = { 3.2f, 2.1f, 1.5f, 1.15f, 0.92f, 0.76f };

float track_height(float x, float z) { return 0.6f * f_sin(x * 0.03f) + 0.5f * f_cos(z * 0.025f); }

static float lookup(const float *t, int last, float v) {
    if (v <= 0.0f) return t[0];
    float p = v * (float)last;
    s32 i = (s32)p;
    if (i >= last) return t[last];
    float f = p - (float)i;
    return t[i] + (t[i + 1] - t[i]) * f;
}

static inline float dot3(const V4 *a, const V4 *b) { return a->x * b->x + a->y * b->y + a->z * b->z; }
static inline void cross3(V4 *o, const V4 *a, const V4 *b) {
    float x = a->y * b->z - a->z * b->y, y = a->z * b->x - a->x * b->z, z = a->x * b->y - a->y * b->x;
    o->x = x; o->y = y; o->z = z; o->w = 0.0f;
}
static inline void norm3(V4 *v) {
    float l = v->x * v->x + v->y * v->y + v->z * v->z;
    if (l > 1e-12f) { l = 1.0f / f_sqrt(l); v->x *= l; v->y *= l; v->z *= l; }
}

void physics_reset(void) {
    for (int i = 0; i < NODES; ++i) {
        float a = (float)i * (6.2831853f / NODES);
        float r = 1.0f + 0.22f * f_sin(a * 3.0f);
        path[i].x = 70.0f * r * f_cos(a); path[i].y = 0.0f; path[i].z = 48.0f * r * f_sin(a); path[i].w = 1.0f;
    }
    for (int i = 0; i <= 32; ++i) {
        float s = (float)i / 32.0f;
        tyre_curve[i] = s < 0.18f ? s / 0.18f : 1.0f - 0.3f * (s - 0.18f);
    }
    for (int i = 0; i <= 16; ++i) { float r = (float)i / 16.0f; torque_curve[i] = 0.55f + 1.5f * r - 1.4f * r * r; }
    for (int i = 0; i < MAX_CARS; ++i) {
        struct Car *c = &cars[i];
        int n = (NODES - i * 2) & (NODES - 1), m = (n + 1) & (NODES - 1);
        c->lane = (i & 1) ? 2.2f : -2.2f;
        c->fwd.x = path[m].x - path[n].x; c->fwd.y = 0.0f; c->fwd.z = path[m].z - path[n].z; c->fwd.w = 0.0f;
        norm3(&c->fwd);
        c->up.x = 0.0f; c->up.y = 1.0f; c->up.z = 0.0f; c->up.w = 0.0f;
        cross3(&c->right, &c->up, &c->fwd);
        c->pos.x = path[n].x + c->right.x * c->lane; c->pos.z = path[n].z + c->right.z * c->lane; c->pos.w = 1.0f;
        c->pos.y = track_height(c->pos.x, c->pos.z) + 0.55f;
        c->vel.x = c->fwd.x * 18.0f; c->vel.y = 0.0f; c->vel.z = c->fwd.z * 18.0f; c->vel.w = 0.0f;
        c->ang.x = c->ang.y = c->ang.z = c->ang.w = 0.0f;
        c->steer = 0.0f; c->throttle = 0.7f; c->rpm = 3000.0f; c->gear = 1; c->node = m;
        for (int w = 0; w < 4; ++w) { c->wheel_spin[w] = 0.0f; c->wheel_load[w] = 3000.0f; c->susp[w] = 0.1f; }
    }
}

static void drive(struct Car *c, float dt) {
    const V4 *t = &path[c->node];
    V4 to, side;
    side.x = path[(c->node + 1) & (NODES - 1)].z - t->z; side.y = 0.0f; side.z = t->x - path[(c->node + 1) & (NODES - 1)].x; side.w = 0.0f;
    norm3(&side);
    to.x = t->x - side.x * c->lane - c->pos.x; to.y = 0.0f; to.z = t->z - side.z * c->lane - c->pos.z; to.w = 0.0f;
    float d2 = to.x * to.x + to.z * to.z;
    if (d2 < 150.0f) c->node = (c->node + 1) & (NODES - 1);
    norm3(&to);
    float want = dot3(&to, &c->right) * 2.2f;
    want = f_max(-0.6f, f_min(0.6f, want));
    c->steer += (want - c->steer) * f_min(1.0f, dt * 9.0f);
    float speed = dot3(&c->vel, &c->fwd);
    float target = 27.0f - 24.0f * f_abs(want);
    c->throttle = f_max(-1.0f, f_min(1.0f, (target - speed) * 0.25f));
    float r = speed * gear_ratio[c->gear] * 3.6f * 9.0f + 900.0f;
    if (r > 7200.0f && c->gear < 5) ++c->gear;
    else if (r < 2600.0f && c->gear > 0) --c->gear;
    c->rpm = f_max(900.0f, f_min(8000.0f, r));
}

static void step(struct Car *c, float dt) {
    static const float wx[4] = { -0.78f, 0.78f, -0.78f, 0.78f }, wz[4] = { 1.32f, 1.32f, -1.28f, -1.28f };
    const float mass = 1180.0f, rest = 0.32f, rate = 32000.0f, damp = 3400.0f;
    V4 force = { 0.0f, -9.81f * mass, 0.0f, 0.0f }, torque = { 0.0f, 0.0f, 0.0f, 0.0f };
    const float engine = lookup(torque_curve, 16, c->rpm * (1.0f / 8000.0f)) * gear_ratio[c->gear] * 1650.0f;
    const float cs = f_cos(c->steer), sn = f_sin(c->steer);
    for (int w = 0; w < 4; ++w) {
        V4 arm, at, v, n, f, s, spin;
        arm.x = c->right.x * wx[w] + c->fwd.x * wz[w]; arm.y = c->right.y * wx[w] + c->fwd.y * wz[w]; arm.z = c->right.z * wx[w] + c->fwd.z * wz[w]; arm.w = 0.0f;
        at.x = c->pos.x + arm.x; at.y = c->pos.y + arm.y; at.z = c->pos.z + arm.z;
        const float h = at.y - track_height(at.x, at.z);
        const float squeeze = rest + 0.34f - h;
        cross3(&spin, &c->ang, &arm);
        v.x = c->vel.x + spin.x; v.y = c->vel.y + spin.y; v.z = c->vel.z + spin.z;
        float load = squeeze > 0.0f ? squeeze * rate - v.y * damp : 0.0f;
        load = f_max(0.0f, f_min(14000.0f, load));
        c->susp[w] = f_max(0.0f, f_min(rest, squeeze));
        c->wheel_load[w] += (load - c->wheel_load[w]) * 0.5f;
        n.x = 0.0f; n.y = 1.0f; n.z = 0.0f;
        if (w < 2) { f.x = c->fwd.x * cs + c->right.x * sn; f.y = c->fwd.y * cs + c->right.y * sn; f.z = c->fwd.z * cs + c->right.z * sn; }
        else { f.x = c->fwd.x; f.y = c->fwd.y; f.z = c->fwd.z; }
        cross3(&s, &n, &f);
        const float vf = dot3(&v, &f), vs = dot3(&v, &s);
        const float slip = f_abs(vs) / (f_abs(vf) + 1.5f);
        const float grip = load * 1.15f * lookup(tyre_curve, 32, f_min(1.0f, slip));
        const float lateral = vs > 0.0f ? -grip : grip;
        float drive_force = w >= 2 ? (c->throttle > 0.0f ? c->throttle * engine * 0.5f : c->throttle * load * 0.6f) : (c->throttle < 0.0f ? c->throttle * load * 0.8f : 0.0f);
        drive_force = f_max(-load, f_min(load, drive_force)) - vf * 6.0f;
        const float fx = f.x * drive_force + s.x * lateral, fy = load, fz = f.z * drive_force + s.z * lateral;
        force.x += fx; force.y += fy; force.z += fz;
        V4 total = { fx, fy, fz, 0.0f }, t;
        arm.y -= 0.3f;
        cross3(&t, &arm, &total);
        torque.x += t.x; torque.y += t.y; torque.z += t.z;
        c->wheel_spin[w] += vf * dt * 3.0f;
        if (c->wheel_spin[w] > 6.2831853f) c->wheel_spin[w] -= 6.2831853f;
    }
    const float drag = 0.42f * f_sqrt(dot3(&c->vel, &c->vel));
    force.x -= c->vel.x * drag; force.z -= c->vel.z * drag;
    const float im = dt / mass;
    c->vel.x += force.x * im; c->vel.y += force.y * im; c->vel.z += force.z * im;
    c->pos.x += c->vel.x * dt; c->pos.y += c->vel.y * dt; c->pos.z += c->vel.z * dt;
    const float ii = dt / 1900.0f, keep = 1.0f - 2.0f * dt;
    c->ang.x = (c->ang.x + torque.x * ii) * keep; c->ang.y = (c->ang.y + torque.y * ii) * keep; c->ang.z = (c->ang.z + torque.z * ii) * keep;
    V4 df, du;
    cross3(&df, &c->ang, &c->fwd); cross3(&du, &c->ang, &c->up);
    c->fwd.x += df.x * dt; c->fwd.y += df.y * dt; c->fwd.z += df.z * dt;
    c->up.x += du.x * dt; c->up.y += du.y * dt; c->up.z += du.z * dt;
    norm3(&c->fwd);
    cross3(&c->right, &c->up, &c->fwd); norm3(&c->right);
    cross3(&c->up, &c->fwd, &c->right);
}

NOINLINE void physics_step(int count, float dt) {
    for (int i = 0; i < count; ++i) {
        drive(&cars[i], dt);
        for (int k = 0; k < 4; ++k) step(&cars[i], dt * 0.25f);
    }
    for (int i = 0; i < count; ++i)
        for (int j = i + 1; j < count; ++j) {
            float dx = cars[j].pos.x - cars[i].pos.x, dz = cars[j].pos.z - cars[i].pos.z, d = dx * dx + dz * dz;
            if (d > 9.0f || d < 0.0001f) continue;
            float l = f_sqrt(d), push = (3.0f - l) * 0.5f / l;
            cars[i].pos.x -= dx * push; cars[i].pos.z -= dz * push;
            cars[j].pos.x += dx * push; cars[j].pos.z += dz * push;
        }
}

u32 physics_checksum(int count) {
    u32 h = 2166136261u;
    for (int i = 0; i < count; ++i) {
        const u32 *p = (const u32 *)&cars[i];
        for (u32 k = 0; k < sizeof(struct Car) / 4 - 2; ++k) h = (h ^ p[k]) * 16777619u;
    }
    return h;
}

void car_matrix(M4 *m, const struct Car *c) {
    m->c[0] = c->right; m->c[1] = c->up; m->c[2] = c->fwd; m->c[3] = c->pos;
    m->c[0].w = m->c[1].w = m->c[2].w = 0.0f; m->c[3].w = 1.0f;
}
