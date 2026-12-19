#pragma once
typedef unsigned char u8; typedef signed char s8;
typedef unsigned short u16; typedef signed short s16;
typedef unsigned int u32; typedef signed int s32;
typedef unsigned long long u64; typedef signed long long s64;
#define ALIGN16 __attribute__((aligned(16)))
#define NOINLINE __attribute__((noinline))

#define MAILBOX_ADDRESS 0x000F0000u
enum { MODE_SCENE, MODE_LOGIC, MODE_PHYSICS, MODE_MATRIX, MODE_LISTS, MODE_COUNT };
struct Mailbox {
    u32 mode, cars, view, freeze;
    u32 frame, vertices, strips, iterations;
    u32 checksum[MODE_COUNT];
    u32 ready;
    u32 limit;
    u32 run;
    u32 started, wide;
};
#define MB (*(volatile struct Mailbox *)MAILBOX_ADDRESS)
#define MAX_CARS 32

typedef struct { float x, y, z, w; } ALIGN16 V4;
typedef struct { V4 c[4]; } ALIGN16 M4;

float f_sin(float a);
float f_cos(float a);
#ifdef HOST
static inline float f_sqrt(float a) { return __builtin_sqrtf(a); }
#else
static inline float f_sqrt(float a) { register float x __asm__("$f1") = a; register float r __asm__("$f0"); __asm__(".word 0x46010004" : "=f"(r) : "f"(x)); return r; }
#endif
static inline float f_abs(float a) { return a < 0.0f ? -a : a; }
static inline float f_min(float a, float b) { return a < b ? a : b; }
static inline float f_max(float a, float b) { return a > b ? a : b; }

void *memcpy(void *d, const void *s, unsigned long n);
void *memset(void *d, int v, unsigned long n);

#ifndef HOST
static inline void m4_mul(M4 *out, const M4 *a, const M4 *b) {
    __asm__ volatile(
        "lqc2 $vf4,0(%1)\n\tlqc2 $vf5,16(%1)\n\tlqc2 $vf6,32(%1)\n\tlqc2 $vf7,48(%1)\n\t"
        "lqc2 $vf8,0(%2)\n\tlqc2 $vf9,16(%2)\n\tlqc2 $vf10,32(%2)\n\tlqc2 $vf11,48(%2)\n\t"
        "vmulax.xyzw $ACC,$vf4,$vf8x\n\tvmadday.xyzw $ACC,$vf5,$vf8y\n\tvmaddaz.xyzw $ACC,$vf6,$vf8z\n\tvmaddw.xyzw $vf12,$vf7,$vf8w\n\t"
        "vmulax.xyzw $ACC,$vf4,$vf9x\n\tvmadday.xyzw $ACC,$vf5,$vf9y\n\tvmaddaz.xyzw $ACC,$vf6,$vf9z\n\tvmaddw.xyzw $vf13,$vf7,$vf9w\n\t"
        "vmulax.xyzw $ACC,$vf4,$vf10x\n\tvmadday.xyzw $ACC,$vf5,$vf10y\n\tvmaddaz.xyzw $ACC,$vf6,$vf10z\n\tvmaddw.xyzw $vf14,$vf7,$vf10w\n\t"
        "vmulax.xyzw $ACC,$vf4,$vf11x\n\tvmadday.xyzw $ACC,$vf5,$vf11y\n\tvmaddaz.xyzw $ACC,$vf6,$vf11z\n\tvmaddw.xyzw $vf15,$vf7,$vf11w\n\t"
        "sqc2 $vf12,0(%0)\n\tsqc2 $vf13,16(%0)\n\tsqc2 $vf14,32(%0)\n\tsqc2 $vf15,48(%0)\n\t"
        :: "r"(out), "r"(a), "r"(b) : "memory");
}
static inline void m4_apply(V4 *out, const M4 *m, const V4 *v) {
    __asm__ volatile(
        "lqc2 $vf4,0(%1)\n\tlqc2 $vf5,16(%1)\n\tlqc2 $vf6,32(%1)\n\tlqc2 $vf7,48(%1)\n\tlqc2 $vf8,0(%2)\n\t"
        "vmulax.xyzw $ACC,$vf4,$vf8x\n\tvmadday.xyzw $ACC,$vf5,$vf8y\n\tvmaddaz.xyzw $ACC,$vf6,$vf8z\n\tvmaddw.xyzw $vf12,$vf7,$vf8w\n\t"
        "sqc2 $vf12,0(%0)\n\t" :: "r"(out), "r"(m), "r"(v) : "memory");
}

#endif

struct Car {
    V4 pos, vel, ang, right, up, fwd;
    float wheel_spin[4], wheel_load[4], susp[4], steer, throttle, rpm, lane;
    s32 gear, node;
    float pad[2];
} ALIGN16;
extern struct Car cars[MAX_CARS];
void physics_reset(void);
void physics_step(int count, float dt);
u32 physics_checksum(int count);
void car_matrix(M4 *m, const struct Car *c);
float track_height(float x, float z);

u32 logic_run(u32 seed);
void logic_reset(void);

struct Strip { u32 addr; u16 qwc; u16 vertices; };
extern struct Strip car_strips[], track_strips[];
extern int car_strip_count, car_body_strips, track_strip_count;
void model_build(void);
