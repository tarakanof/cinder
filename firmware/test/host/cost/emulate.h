#pragma once

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LO 0x41fff000u
#define STOP 0x7ffffff0u
#define A(i) R[b + (i)]
#define MEM(a) mem_at(a)

static uint8_t mem[4 << 20];
static uint32_t R[4096], sar, b, callinc, top, lbeg, lend, lcount;
static float f[16];
static uint8_t B[16];

static inline void *mem_at(uint32_t a)
{
    if (a - LO >= sizeof mem) {
        printf("bad address %x\n", a);
        exit(1);
    }
    return mem + (a - LO);
}

static inline float F(uint32_t v) { float x; memcpy(&x, &v, 4); return x; }
static inline uint32_t U(float x) { uint32_t v; memcpy(&v, &x, 4); return v; }
static inline int32_t clampi(float x) { return x != x || x >= 2147483648.f ? INT32_MAX : x <= -2147483648.f ? INT32_MIN : (int32_t)x; }
static inline uint32_t clampu(float x) { return x != x || x >= 4294967296.f ? UINT32_MAX : x < 0 ? (uint32_t)clampi(x) : (uint32_t)x; }

#include <gen.h>

typedef struct { double px, steps, areas, ins, cyc; uint64_t of[NFN]; } sum_t;

static uint32_t call(sum_t *s, uint32_t fn, int x, int y, int z)
{
    memset(ins, 0, sizeof ins);
    memset(cyc, 0, sizeof cyc);
    b = 0;
    callinc = 8;
    R[1] = LO + sizeof mem - 64;
    R[8] = (STOP & 0x3fffffff) | 2u << 30;
    R[10] = (uint32_t)x;
    R[11] = (uint32_t)y;
    R[12] = (uint32_t)z;
    run(fn);
    for (int i = 0; s && i < NFN; i++) s->ins += (double)ins[i], s->cyc += (double)cyc[i], s->of[i] += cyc[i];
    return R[10];
}
