/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * AGSL to Metal Shading Language.
 *
 * AGSL is SkSL: GLSL ES-like, with half/float vector types (which MSL has too), `uniform shader` children sampled with
 * .eval(coord), and a main(float2 coord) returning a premultiplied colour. The translation keeps the app's code as it is and
 * changes what MSL needs changed:
 *   - its functions become member functions of a struct (HuskProg) whose members are the uniforms and the children, so they
 *     read uniforms as AGSL code does; constants and struct types go before it, at program scope;
 *   - half is float (Android's GPUs compute mediump in at least as much precision as an app's coordinates need);
 *     vecN/ivecN/bvecN/matN are the MSL types; out/inout parameters are references; in and precision qualifiers go;
 *   - GLSL's functions MSL lacks or spells otherwise (mod, atan(y, x), inversesqrt, radians, degrees, and the forms that take a
 *     scalar for a vector: max(v, 0.0), clamp(v, 0.0, 1.0), mix(a, b, t), step, smoothstep) are given in a prelude;
 *   - names that are keywords in MSL (C++) get an underscore; array constructors float[3](...) become braces.
 * The kernel then sets the members from the uniform block and the child descriptions, and writes main() for each pixel.
 */
#include "husk-tl-agsl.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- growing strings */
typedef struct { char *s; size_t n, cap; } sb;
static void sb_add(sb *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        while (cap < b->n + n + 1) cap *= 2;
        char *ns = realloc(b->s, cap);
        if (!ns) return;
        b->s = ns; b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void sb_str(sb *b, const char *s) { sb_add(b, s, strlen(s)); }
static void sb_fmt(sb *b, const char *fmt, ...)
{
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) sb_add(b, tmp, (size_t)(n < (int)sizeof(tmp) ? n : (int)sizeof(tmp) - 1));
}

/* ---- tokens */
enum { T_ID, T_NUM, T_PUNCT, T_WS, T_PP };
typedef struct { int k; const char *s; int n; } tok;
typedef struct { tok *t; int n, cap; } toks;

static void tk_push(toks *v, int k, const char *s, int n)
{
    if (v->n == v->cap) {
        int cap = v->cap ? v->cap * 2 : 256;
        tok *t = realloc(v->t, sizeof(tok) * (size_t)cap);
        if (!t) return;
        v->t = t; v->cap = cap;
    }
    v->t[v->n].k = k; v->t[v->n].s = s; v->t[v->n].n = n;
    v->n++;
}
static void tokenize(const char *s, toks *out)
{
    const char *p = s;
    bool line_start = true;
    while (*p) {
        const char *b = p;
        if (*p == '/' && p[1] == '/') { while (*p && *p != '\n') p++; tk_push(out, T_WS, b, (int)(p - b)); continue; }
        if (*p == '/' && p[1] == '*') { p += 2; while (*p && !(*p == '*' && p[1] == '/')) p++; if (*p) p += 2; tk_push(out, T_WS, b, (int)(p - b)); continue; }
        if (isspace((unsigned char)*p)) {
            while (isspace((unsigned char)*p)) { if (*p == '\n') line_start = true; p++; }
            tk_push(out, T_WS, b, (int)(p - b));
            continue;
        }
        if (*p == '#' && line_start) {
            while (*p && *p != '\n') { if (*p == '\\' && p[1] == '\n') p++; p++; }
            tk_push(out, T_PP, b, (int)(p - b));
            continue;
        }
        line_start = false;
        if (isalpha((unsigned char)*p) || *p == '_') {
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            tk_push(out, T_ID, b, (int)(p - b));
            continue;
        }
        if (isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))) {
            bool hex = p[0] == '0' && (p[1] == 'x' || p[1] == 'X');
            while (isalnum((unsigned char)*p) || *p == '.' || ((*p == '+' || *p == '-') && !hex && (p[-1] == 'e' || p[-1] == 'E'))) p++;
            tk_push(out, T_NUM, b, (int)(p - b));
            continue;
        }
        tk_push(out, T_PUNCT, p, 1);
        p++;
    }
}
static bool is(const tok *t, const char *s) { return (int)strlen(s) == t->n && !memcmp(t->s, s, (size_t)t->n); }
static bool ispunct_(const tok *t, char c) { return t->k == T_PUNCT && t->s[0] == c; }

/* ---- names */
static const char *const k_types[][2] = {
    { "half", "float" }, { "half2", "float2" }, { "half3", "float3" }, { "half4", "float4" },
    { "half2x2", "float2x2" }, { "half3x3", "float3x3" }, { "half4x4", "float4x4" },
    { "half2x3", "float2x3" }, { "half2x4", "float2x4" }, { "half3x2", "float3x2" }, { "half3x4", "float3x4" },
    { "half4x2", "float4x2" }, { "half4x3", "float4x3" },
    { "vec2", "float2" }, { "vec3", "float3" }, { "vec4", "float4" },
    { "ivec2", "int2" }, { "ivec3", "int3" }, { "ivec4", "int4" },
    { "bvec2", "bool2" }, { "bvec3", "bool3" }, { "bvec4", "bool4" },
    { "mat2", "float2x2" }, { "mat3", "float3x3" }, { "mat4", "float4x4" },
    { "mat2x2", "float2x2" }, { "mat3x3", "float3x3" }, { "mat4x4", "float4x4" },
    { "short", "int" }, { "short2", "int2" }, { "short3", "int3" }, { "short4", "int4" },
    { "ushort", "uint" }, { "ushort2", "uint2" }, { "ushort3", "uint3" }, { "ushort4", "uint4" },
};
/* MSL (C++) keywords and Metal's own names that are not GLSL's: an app's identifier with one of these names gets an underscore */
static const char *const k_reserved[] = {
    "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "catch", "char", "char16_t", "char32_t", "class",
    "compl", "constexpr", "const_cast", "decltype", "delete", "device", "double", "dynamic_cast", "enum", "explicit", "export",
    "extern", "friend", "goto", "inline", "kernel", "long", "mutable", "namespace", "new", "noexcept", "not", "not_eq",
    "nullptr", "operator", "or", "or_eq", "private", "protected", "public", "register", "reinterpret_cast", "signed", "sizeof",
    "static", "static_assert", "static_cast", "template", "this", "thread", "thread_local", "throw", "try", "typedef", "typeid",
    "typename", "union", "unsigned", "using", "virtual", "volatile", "wchar_t", "xor", "xor_eq", "constant", "threadgroup",
    "fragment", "vertex", "texture", "sampler", "uchar", "size_t", "ptrdiff_t", "vec", "matrix", "metal", "uchar2", "uchar3",
    "uchar4", "packed_float2", "packed_float3", "packed_float4", "visible", "access", "array", "simd", "U", "C", "PIX", "ST",
    "OUT", "I", "P", "gid", "M_PI_F",
};
static const char *map_type(const tok *t)
{
    for (size_t i = 0; i < sizeof(k_types) / sizeof(k_types[0]); i++) if (is(t, k_types[i][0])) return k_types[i][1];
    return NULL;
}
static bool reserved(const tok *t)
{
    if (t->n >= 5 && !memcmp(t->s, "husk_", 5)) return true;
    for (size_t i = 0; i < sizeof(k_reserved) / sizeof(k_reserved[0]); i++) if (is(t, k_reserved[i])) return true;
    return false;
}
static bool is_qualifier(const tok *t) { return is(t, "highp") || is(t, "mediump") || is(t, "lowp") || is(t, "in") || is(t, "noperspective") || is(t, "flat"); }
/* an identifier as MSL gets it */
static void emit_id(sb *o, const tok *t)
{
    const char *m = map_type(t);
    if (m) { sb_str(o, m); return; }
    if (is(t, "main")) { sb_str(o, "husk_main"); return; }
    sb_add(o, t->s, (size_t)t->n);
    if (reserved(t)) sb_str(o, "_");
}
static void name_of(const tok *t, char *out, size_t n)
{
    sb b = { 0 };
    emit_id(&b, t);
    snprintf(out, n, "%s", b.s ? b.s : "");
    free(b.s);
}
static bool type_name(const tok *t)
{
    if (t->k != T_ID) return false;
    if (map_type(t)) return true;
    static const char *const base[] = { "float", "float2", "float3", "float4", "int", "int2", "int3", "int4", "uint", "uint2", "uint3",
                                        "uint4", "bool", "bool2", "bool3", "bool4", "float2x2", "float3x3", "float4x4" };
    for (size_t i = 0; i < sizeof(base) / sizeof(base[0]); i++) if (is(t, base[i])) return true;
    return false;
}
static int next_nonws(const toks *v, int i, int end) { while (i < end && v->t[i].k == T_WS) i++; return i; }

/* tokens [b, e) as MSL: names mapped, qualifiers dropped, array constructors as braces */
static void emit_range(sb *o, const toks *v, int b, int e)
{
    int conv[64], nconv = 0, depth = 0;
    for (int i = b; i < e; i++) {
        const tok *t = &v->t[i];
        if (t->k == T_ID) {
            if (is_qualifier(t)) continue;
            /* float[3](a, b, c) */
            int j = next_nonws(v, i + 1, e);
            if (type_name(t) && j < e && ispunct_(&v->t[j], '[')) {
                int k = j + 1;
                while (k < e && !ispunct_(&v->t[k], ']')) k++;
                int l = next_nonws(v, k + 1, e);
                if (k < e && l < e && ispunct_(&v->t[l], '(') && nconv < 64) {
                    sb_str(o, "{");
                    conv[nconv++] = depth;
                    depth++;
                    i = l;
                    continue;
                }
            }
            emit_id(o, t);
            continue;
        }
        if (ispunct_(t, '(')) depth++;
        if (ispunct_(t, ')')) {
            depth--;
            if (nconv && conv[nconv - 1] == depth) { nconv--; sb_str(o, "}"); continue; }
        }
        sb_add(o, t->s, (size_t)t->n);
    }
}

static int type_floats(const char *t, bool *is_int)
{
    *is_int = !strncmp(t, "int", 3) || !strncmp(t, "uint", 4) || !strncmp(t, "bool", 4);
    if (!strcmp(t, "float2x2")) return 4;
    if (!strcmp(t, "float3x3")) return 9;
    if (!strcmp(t, "float4x4")) return 16;
    size_t n = strlen(t);
    char last = n ? t[n - 1] : 0;
    if (last >= '2' && last <= '4') return last - '0';
    return 1;
}

/* `uniform T name;`, `uniform T name[N];`, `uniform T[N] name;`, `layout(color) uniform half4 c;`, `uniform shader s;`, lists */
static bool parse_uniform(agsl_info *in, sb *members, const toks *v, int b, int e)
{
    int i = b;
    char type[32] = "";
    int arr = 0;
    bool have_type = false;
    for (; i < e; i++) {
        const tok *t = &v->t[i];
        if (t->k == T_WS) continue;
        if (is(t, "layout")) {                                  /* layout(...) */
            int j = next_nonws(v, i + 1, e);
            if (j < e && ispunct_(&v->t[j], '(')) { while (j < e && !ispunct_(&v->t[j], ')')) j++; i = j; }
            continue;
        }
        if (is(t, "uniform") || is_qualifier(t) || is(t, "const")) continue;
        if (!have_type) {
            if (t->k != T_ID) return false;
            const char *m = map_type(t);
            snprintf(type, sizeof(type), "%.*s", m ? (int)strlen(m) : t->n, m ? m : t->s);
            have_type = true;
            int j = next_nonws(v, i + 1, e);
            if (j < e && ispunct_(&v->t[j], '[')) {             /* float[7] name */
                int k = next_nonws(v, j + 1, e);
                if (k < e && v->t[k].k == T_NUM) arr = atoi(v->t[k].s);
                while (k < e && !ispunct_(&v->t[k], ']')) k++;
                i = k;
            }
            continue;
        }
        if (t->k != T_ID) { if (ispunct_(t, ',') || ispunct_(t, ';')) continue; return false; }
        /* a name, maybe [N] after it */
        int count = arr;
        int j = next_nonws(v, i + 1, e);
        if (j < e && ispunct_(&v->t[j], '[')) {
            int k = next_nonws(v, j + 1, e);
            if (k < e && v->t[k].k == T_NUM) count = atoi(v->t[k].s);
            while (k < e && !ispunct_(&v->t[k], ']')) k++;
            j = k + 1;
        }
        char name[64];
        name_of(t, name, sizeof(name));
        if (!strcmp(type, "shader") || !strcmp(type, "colorFilter") || !strcmp(type, "blender")) {
            if (in->nc >= 16) return false;
            agsl_child *c = &in->c[in->nc++];
            snprintf(c->name, sizeof(c->name), "%.*s", t->n, t->s);
            c->kind = !strcmp(type, "shader") ? AGSL_CHILD_SHADER : !strcmp(type, "colorFilter") ? AGSL_CHILD_FILTER : AGSL_CHILD_BLENDER;
            sb_fmt(members, "    %s %s;\n", c->kind == AGSL_CHILD_SHADER ? "HuskShader" : c->kind == AGSL_CHILD_FILTER ? "HuskFilter" : "HuskBlender", name);
        } else {
            if (in->nu >= 64) return false;
            agsl_uniform *u = &in->u[in->nu++];
            snprintf(u->name, sizeof(u->name), "%.*s", t->n, t->s);
            u->size = type_floats(type, &u->is_int);
            u->count = count > 0 ? count : 1;
            u->off = in->nfloats;
            snprintf(u->type, sizeof(u->type), "%s", type);
            in->nfloats += u->size * u->count;
            if (count > 0) sb_fmt(members, "    %s %s[%d];\n", type, name, count);
            else sb_fmt(members, "    %s %s;\n", type, name);
        }
        i = j - 1;
    }
    return have_type;
}

/* the kernel's statement setting a uniform member from the block */
static void emit_uniform_init(sb *o, const agsl_uniform *u, const char *type)
{
    char name[80];
    tok t = { T_ID, u->name, (int)strlen(u->name) };
    name_of(&t, name, sizeof(name));
    for (int e = 0; e < u->count; e++) {
        char lhs[100];
        if (u->count > 1) snprintf(lhs, sizeof(lhs), "P.%s[%d]", name, e);
        else snprintf(lhs, sizeof(lhs), "P.%s", name);
        int o0 = u->off + e * u->size;
        const char *conv = !strncmp(type, "bool", 4) ? "(0.0 != " : !strncmp(type, "uint", 4) ? "uint(" : !strncmp(type, "int", 3) ? "int(" : "(";
        if (u->size == 1) { sb_fmt(o, "    %s = %sU[%d]);\n", lhs, conv, o0); continue; }
        if (u->size == 4 && !strcmp(type, "float2x2")) { sb_fmt(o, "    %s = float2x2(float2(U[%d], U[%d]), float2(U[%d], U[%d]));\n", lhs, o0, o0 + 1, o0 + 2, o0 + 3); continue; }
        if (u->size == 9) { sb_fmt(o, "    %s = float3x3(float3(U[%d], U[%d], U[%d]), float3(U[%d], U[%d], U[%d]), float3(U[%d], U[%d], U[%d]));\n", lhs, o0, o0 + 1, o0 + 2, o0 + 3, o0 + 4, o0 + 5, o0 + 6, o0 + 7, o0 + 8); continue; }
        if (u->size == 16) {
            sb_fmt(o, "    %s = float4x4(", lhs);
            for (int c = 0; c < 4; c++) sb_fmt(o, "%sfloat4(U[%d], U[%d], U[%d], U[%d])", c ? ", " : "", o0 + 4 * c, o0 + 4 * c + 1, o0 + 4 * c + 2, o0 + 4 * c + 3);
            sb_str(o, ");\n");
            continue;
        }
        sb_fmt(o, "    %s = %s(", lhs, type);
        for (int k = 0; k < u->size; k++) sb_fmt(o, "%s%sU[%d])", k ? ", " : "", conv, o0 + k);
        sb_str(o, ");\n");
    }
}

static const char k_prelude[] =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "#define HUSK_V1(F) inline float2 F(float2 a, float b) { return metal::F(a, float2(b)); } inline float3 F(float3 a, float b) { return metal::F(a, float3(b)); } inline float4 F(float4 a, float b) { return metal::F(a, float4(b)); }\n"
    "HUSK_V1(min) HUSK_V1(max)\n"
    "inline float2 clamp(float2 x, float a, float b) { return metal::clamp(x, float2(a), float2(b)); }\n"
    "inline float3 clamp(float3 x, float a, float b) { return metal::clamp(x, float3(a), float3(b)); }\n"
    "inline float4 clamp(float4 x, float a, float b) { return metal::clamp(x, float4(a), float4(b)); }\n"
    "inline float2 mix(float2 x, float2 y, float a) { return metal::mix(x, y, float2(a)); }\n"
    "inline float3 mix(float3 x, float3 y, float a) { return metal::mix(x, y, float3(a)); }\n"
    "inline float4 mix(float4 x, float4 y, float a) { return metal::mix(x, y, float4(a)); }\n"
    "inline float2 step(float e, float2 x) { return metal::step(float2(e), x); }\n"
    "inline float3 step(float e, float3 x) { return metal::step(float3(e), x); }\n"
    "inline float4 step(float e, float4 x) { return metal::step(float4(e), x); }\n"
    "inline float2 smoothstep(float a, float b, float2 x) { return metal::smoothstep(float2(a), float2(b), x); }\n"
    "inline float3 smoothstep(float a, float b, float3 x) { return metal::smoothstep(float3(a), float3(b), x); }\n"
    "inline float4 smoothstep(float a, float b, float4 x) { return metal::smoothstep(float4(a), float4(b), x); }\n"
    "inline float mod(float x, float y) { return x - y * floor(x / y); }\n"
    "inline float2 mod(float2 x, float2 y) { return x - y * floor(x / y); }\n"
    "inline float3 mod(float3 x, float3 y) { return x - y * floor(x / y); }\n"
    "inline float4 mod(float4 x, float4 y) { return x - y * floor(x / y); }\n"
    "inline float2 mod(float2 x, float y) { return x - y * floor(x / y); }\n"
    "inline float3 mod(float3 x, float y) { return x - y * floor(x / y); }\n"
    "inline float4 mod(float4 x, float y) { return x - y * floor(x / y); }\n"
    "inline float atan(float y, float x) { return metal::atan2(y, x); }\n"
    "inline float2 atan(float2 y, float2 x) { return metal::atan2(y, x); }\n"
    "inline float3 atan(float3 y, float3 x) { return metal::atan2(y, x); }\n"
    "inline float4 atan(float4 y, float4 x) { return metal::atan2(y, x); }\n"
    "inline float inversesqrt(float x) { return metal::rsqrt(x); }\n"
    "inline float2 inversesqrt(float2 x) { return metal::rsqrt(x); }\n"
    "inline float3 inversesqrt(float3 x) { return metal::rsqrt(x); }\n"
    "inline float4 inversesqrt(float4 x) { return metal::rsqrt(x); }\n"
    "inline float radians(float x) { return x * 0.017453292519943295; }\n"
    "inline float2 radians(float2 x) { return x * 0.017453292519943295; }\n"
    "inline float3 radians(float3 x) { return x * 0.017453292519943295; }\n"
    "inline float4 radians(float4 x) { return x * 0.017453292519943295; }\n"
    "inline float degrees(float x) { return x * 57.29577951308232; }\n"
    "inline float2 degrees(float2 x) { return x * 57.29577951308232; }\n"
    "inline float3 degrees(float3 x) { return x * 57.29577951308232; }\n"
    "inline float4 degrees(float4 x) { return x * 57.29577951308232; }\n"
    "inline float4 unpremul(float4 c) { return c.a > 0.0 ? float4(c.rgb / c.a, c.a) : float4(0.0); }\n"
    "inline float4 toLinearSrgb(float4 c) { return c; }\n"
    "inline float3 toLinearSrgb(float3 c) { return c; }\n"
    "inline float4 fromLinearSrgb(float4 c) { return c; }\n"
    "inline float3 fromLinearSrgb(float3 c) { return c; }\n"
    "struct HuskCDesc { int kind, tile, filter, n; int w, h, stride, off; int stop0, p0, p1, p2; float m[6]; float g[6]; };\n"
    "inline float husk_tile(float t, int mode) {\n"
    "    if (mode == 1) return t - floor(t);\n"
    "    if (mode == 2) { float u = t - 2.0 * floor(t * 0.5); return u > 1.0 ? 2.0 - u : u; }\n"
    "    return clamp(t, 0.0, 1.0);\n"
    "}\n"
    "inline int husk_wrap(int x, int n, int mode) {\n"
    "    if (mode == 1) { int r = x % n; return r < 0 ? r + n : r; }\n"
    "    if (mode == 2) { int p = 2 * n; int r = x % p; if (r < 0) r += p; return r < n ? r : p - 1 - r; }\n"
    "    return x < 0 ? 0 : x >= n ? n - 1 : x;\n"
    "}\n"
    "struct HuskShader {\n"
    "    constant HuskCDesc *d;\n"
    "    device const uchar4 *pix;\n"
    "    constant float4 *stops;\n"
    "    float4 texel(int x, int y) const {\n"
    "        if (d->w <= 0 || d->h <= 0) return float4(0.0);\n"
    "        if (d->tile == 3 && (x < 0 || y < 0 || x >= d->w || y >= d->h)) return float4(0.0);\n"
    "        x = husk_wrap(x, d->w, d->tile); y = husk_wrap(y, d->h, d->tile);\n"
    "        return float4(pix[d->off + y * d->stride + x]) * (1.0 / 255.0);\n"
    "    }\n"
    "    float4 eval(float2 p) const {\n"
    "        int k = d->kind;\n"
    "        if (k == 0) return float4(0.0);\n"
    "        if (k == 5) return float4(d->g[0], d->g[1], d->g[2], d->g[3]);\n"
    "        float2 q = float2(d->m[0] * p.x + d->m[1] * p.y + d->m[2], d->m[3] * p.x + d->m[4] * p.y + d->m[5]);\n"
    "        if (k == 1) {\n"
    "            if (d->filter == 0) return texel(int(floor(q.x)), int(floor(q.y)));\n"
    "            float2 s = q - 0.5, f = fract(s);\n"
    "            int x = int(floor(s.x)), y = int(floor(s.y));\n"
    "            return metal::mix(metal::mix(texel(x, y), texel(x + 1, y), f.x), metal::mix(texel(x, y + 1), texel(x + 1, y + 1), f.x), f.y);\n"
    "        }\n"
    "        float t = 0.0;\n"
    "        if (k == 2) { float2 a = float2(d->g[0], d->g[1]), b = float2(d->g[2], d->g[3]) - a; float l2 = dot(b, b); t = l2 > 0.0 ? dot(q - a, b) / l2 : 0.0; }\n"
    "        else if (k == 3) { t = d->g[2] > 0.0 ? length(q - float2(d->g[0], d->g[1])) / d->g[2] : 0.0; }\n"
    "        else { float2 w = q - float2(d->g[0], d->g[1]); t = metal::atan2(w.y, w.x) * (0.5 / M_PI_F); t = t - floor(t); }\n"
    "        if (d->tile == 3 && (t < 0.0 || t > 1.0)) return float4(0.0);\n"
    "        t = husk_tile(t, d->tile);\n"
    "        int n = d->n;\n"
    "        if (n <= 0) return float4(0.0);\n"
    "        float4 c = stops[d->stop0];\n"
    "        if (n > 1 && t > stops[d->stop0 + n].x) {\n"
    "            c = stops[d->stop0 + n - 1];\n"
    "            for (int i = 1; i < n; i++) {\n"
    "                float p0 = stops[d->stop0 + n + i - 1].x, p1 = stops[d->stop0 + n + i].x;\n"
    "                if (t <= p1) { float f = p1 > p0 ? (t - p0) / (p1 - p0) : 1.0; c = metal::mix(stops[d->stop0 + i - 1], stops[d->stop0 + i], f); break; }\n"
    "            }\n"
    "        }\n"
    "        return float4(c.rgb * c.a, c.a);\n"
    "    }\n"
    "};\n"
    "struct HuskFilter { float4 eval(float4 c) const { return c; } };\n"
    "struct HuskBlender { float4 eval(float4 s, float4 d) const { return s + d * (1.0 - s.a); } };\n"
    "struct HuskInfo { float m[6]; int w, h, stride, pad; };\n";

agsl_info *agsl_translate(const char *src)
{
    agsl_info *in = calloc(1, sizeof(*in));
    if (!in) return NULL;
    toks v = { 0 };
    tokenize(src ? src : "", &v);
    sb globals = { 0 }, members = { 0 }, funcs = { 0 };
    sb_str(&globals, "");
    sb_str(&members, "");
    sb_str(&funcs, "");
    bool have_main = false, ok = true;
    int i = 0;
    while (i < v.n && ok) {
        if (v.t[i].k == T_WS) { i++; continue; }
        if (v.t[i].k == T_PP) {
            if (!(v.t[i].n >= 8 && !memcmp(v.t[i].s, "#version", 8))) { sb_add(&globals, v.t[i].s, (size_t)v.t[i].n); sb_str(&globals, "\n"); }
            i++;
            continue;
        }
        /* the statement: up to a ';' at depth 0, or the '}' closing a body (a struct's is followed by its ';') */
        int b = i, depth = 0, e = -1, first_brace = -1, first_paren = -1, first_eq = -1;
        bool is_struct = is(&v.t[b], "struct");
        for (int j = b; j < v.n; j++) {
            const tok *t = &v.t[j];
            if (t->k != T_PUNCT) continue;
            char c = t->s[0];
            if (c == '(' && depth == 0 && first_paren < 0) first_paren = j;
            if (c == '=' && depth == 0 && first_eq < 0) first_eq = j;
            if (c == '{' && depth == 0 && first_brace < 0) first_brace = j;
            if (c == '(' || c == '[' || c == '{') depth++;
            else if (c == ')' || c == ']' || c == '}') {
                depth--;
                if (c == '}' && depth == 0 && !is_struct && first_brace >= 0 && (first_eq < 0 || first_eq > first_brace)) { e = j + 1; break; }
            } else if (c == ';' && depth == 0) { e = j + 1; break; }
        }
        if (e < 0) { snprintf(in->err, sizeof(in->err), "unterminated statement"); ok = false; break; }
        const tok *head = &v.t[b];
        if (is(head, "uniform") || is(head, "layout")) {
            if (!parse_uniform(in, &members, &v, b, e)) { snprintf(in->err, sizeof(in->err), "a uniform it does not read: %.*s", head->n, head->s); ok = false; }
        } else if (is(head, "precision")) {
            /* precision mediump float; */
        } else if (is_struct) {
            emit_range(&globals, &v, b, e);
            sb_str(&globals, "\n");
        } else if (first_brace < 0 || (first_eq >= 0 && first_eq < first_brace)) {
            if (first_paren >= 0 && (first_eq < 0 || first_paren < first_eq)) {
                /* a prototype: the definition follows, and a struct's member cannot be declared twice */
            } else {
                /* a constant at program scope */
                int k = b;
                if (is(&v.t[k], "const")) k++;
                sb_str(&globals, "constant ");
                emit_range(&globals, &v, k, e);
                sb_str(&globals, "\n");
            }
        } else {
            /* a function: its parameters, then its body */
            if (first_paren < 0) { snprintf(in->err, sizeof(in->err), "a declaration it does not read"); ok = false; break; }
            for (int k = b; k < first_paren; k++) if (v.t[k].k == T_ID && is(&v.t[k], "main")) have_main = true;
            emit_range(&funcs, &v, b, first_paren);
            sb_str(&funcs, "(");
            int close = first_paren + 1, d2 = 1;
            for (; close < e; close++) {
                if (ispunct_(&v.t[close], '(')) d2++;
                if (ispunct_(&v.t[close], ')') && --d2 == 0) break;
            }
            int p = first_paren + 1;
            bool first = true;
            while (p < close) {
                int q = p, d3 = 0;
                while (q < close) {
                    if (ispunct_(&v.t[q], '(') || ispunct_(&v.t[q], '[')) d3++;
                    if (ispunct_(&v.t[q], ')') || ispunct_(&v.t[q], ']')) d3--;
                    if (ispunct_(&v.t[q], ',') && d3 == 0) break;
                    q++;
                }
                /* one parameter, [p, q) */
                bool ref = false;
                int name = -1;
                for (int k = p; k < q; k++) {
                    if (v.t[k].k != T_ID) continue;
                    if (is(&v.t[k], "out") || is(&v.t[k], "inout")) ref = true;
                    else if (!is_qualifier(&v.t[k]) && !is(&v.t[k], "const")) name = k;
                }
                if (!first) sb_str(&funcs, ", ");
                first = false;
                if (ref && name >= 0) {
                    sb_str(&funcs, "thread ");
                    for (int k = p; k < name; k++) {
                        if (v.t[k].k == T_ID && (is(&v.t[k], "out") || is(&v.t[k], "inout") || is(&v.t[k], "const"))) continue;
                        emit_range(&funcs, &v, k, k + 1);
                    }
                    sb_str(&funcs, "&");
                    emit_range(&funcs, &v, name, q);
                } else {
                    for (int k = p; k < q; k++) {
                        if (v.t[k].k == T_ID && (is(&v.t[k], "out") || is(&v.t[k], "inout"))) continue;
                        emit_range(&funcs, &v, k, k + 1);
                    }
                }
                p = q + 1;
            }
            sb_str(&funcs, ")");
            emit_range(&funcs, &v, close + 1, e);
            sb_str(&funcs, "\n");
        }
        i = e;
    }
    if (ok && !have_main) { snprintf(in->err, sizeof(in->err), "no main()"); ok = false; }
    if (ok) {
        sb o = { 0 };
        sb_str(&o, k_prelude);
        sb_str(&o, globals.s);
        sb_str(&o, "struct HuskProg {\n");
        sb_str(&o, members.s);
        sb_str(&o, funcs.s);
        sb_str(&o, "};\n");
        sb_str(&o, "kernel void husk_kernel(constant float *U [[buffer(0)]], constant HuskCDesc *C [[buffer(1)]], device const uchar4 *PIX [[buffer(2)]],\n"
                   "                        constant float4 *ST [[buffer(3)]], device uchar4 *OUT [[buffer(4)]], constant HuskInfo &I [[buffer(5)]],\n"
                   "                        uint2 gid [[thread_position_in_grid]]) {\n"
                   "    if (int(gid.x) >= I.w || int(gid.y) >= I.h) return;\n"
                   "    HuskProg P;\n");
        /* the uniforms' members, by their declared types (as the members were written) */
        for (int k = 0; k < in->nu; k++) {
            const agsl_uniform *u = &in->u[k];
            emit_uniform_init(&o, u, u->type);
        }
        for (int k = 0; k < in->nc; k++) {
            if (in->c[k].kind != AGSL_CHILD_SHADER) continue;
            char nm[80];
            tok t = { T_ID, in->c[k].name, (int)strlen(in->c[k].name) };
            name_of(&t, nm, sizeof(nm));
            sb_fmt(&o, "    P.%s.d = &C[%d]; P.%s.pix = PIX; P.%s.stops = ST;\n", nm, k, nm, nm);
        }
        sb_str(&o, "    float2 g = float2(gid) + 0.5;\n"
                   "    float2 coord = float2(I.m[0] * g.x + I.m[1] * g.y + I.m[2], I.m[3] * g.x + I.m[4] * g.y + I.m[5]);\n"
                   "    float4 c = metal::clamp(float4(P.husk_main(coord)), float4(0.0), float4(1.0));\n"
                   "    c.rgb = metal::min(c.rgb, float3(c.a));\n"
                   "    OUT[gid.y * uint(I.stride) + gid.x] = uchar4(c * 255.0 + 0.5);\n"
                   "}\n");
        in->msl = o.s;
    }
    free(globals.s); free(members.s); free(funcs.s); free(v.t);
    return in;
}

void agsl_info_free(agsl_info *info)
{
    if (!info) return;
    free(info->msl);
    free(info);
}
int agsl_uniform_index(const agsl_info *info, const char *name)
{
    for (int i = 0; info && name && i < info->nu; i++) if (!strcmp(info->u[i].name, name)) return i;
    return -1;
}
int agsl_child_index(const agsl_info *info, const char *name)
{
    for (int i = 0; info && name && i < info->nc; i++) if (!strcmp(info->c[i].name, name)) return i;
    return -1;
}
