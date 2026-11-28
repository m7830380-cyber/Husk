/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * AGSL (android.graphics.RuntimeShader) for Java apps: the shader's source is translated to Metal Shading Language
 * (husk-tl-agsl.c) and run on the GPU over the pixels it is asked for (husk-tl-agsl-metal.m).
 */
#ifndef HUSK_TL_AGSL_H
#define HUSK_TL_AGSL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { AGSL_CHILD_SHADER, AGSL_CHILD_FILTER, AGSL_CHILD_BLENDER };

typedef struct agsl_uniform {
    char name[64];                  /* as the app names it (setFloatUniform) */
    int off;                        /* where its floats start in the uniform block */
    int size;                       /* floats per element */
    int count;                      /* 1, or the array's length */
    bool is_int;
    char type[32];                  /* its MSL type */
} agsl_uniform;

typedef struct agsl_child { char name[64]; int kind; } agsl_child;

typedef struct agsl_info {
    agsl_uniform u[64];
    int nu, nfloats;
    agsl_child c[16];
    int nc;
    char *msl;                      /* the Metal source, with kernel husk_kernel */
    char err[256];                  /* why it could not be translated (msl is NULL then) */
} agsl_info;

agsl_info *agsl_translate(const char *src);
void agsl_info_free(agsl_info *info);
int agsl_uniform_index(const agsl_info *info, const char *name);
int agsl_child_index(const agsl_info *info, const char *name);

/* What a child shader is, as the kernel reads it (struct HuskCDesc in the Metal source: keep the two the same) */
enum { AGSL_C_NONE, AGSL_C_IMAGE, AGSL_C_LINEAR, AGSL_C_RADIAL, AGSL_C_SWEEP, AGSL_C_COLOR };
typedef struct agsl_cdesc {
    int32_t kind, tile, filter, n;  /* tile: 0 clamp 1 repeat 2 mirror 3 decal; filter: 1 linear; n: gradient stops */
    int32_t w, h, stride, off;      /* an image: its size, row length in pixels, first pixel in the pixel buffer */
    int32_t stop0, pad0, pad1, pad2;/* a gradient: first of its colours in the stop buffer (its positions follow, in .x) */
    float m[6];                     /* the shader's coordinates from the calling shader's: a b c / d e f */
    float g[6];                     /* linear x0 y0 x1 y1; radial cx cy r; sweep cx cy; colour r g b a (premultiplied) */
} agsl_cdesc;

/* The pipeline for a translated source (compiled once and kept, keyed by the source); NULL with err set when it does not compile */
void *agsl_pipeline(const char *msl, char *err, size_t errn);
/* Run it over w x h pixels written to out (premultiplied RGBA rows, stride bytes apart): pixel (x, y) is the shader's main()
   at m * (x + 0.5, y + 0.5). Children read pixels from pix and gradient stops from stops. */
bool agsl_run(void *pipeline, const float *u, int nu, const agsl_cdesc *c, int nc, const uint8_t *pix, size_t npix,
              const float *stops, int nstops, uint8_t *out, int w, int h, size_t stride, const float m[6]);

#endif
