/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * AGSL shaders, translated to Metal (husk-tl-agsl.c), run on the GPU: a compute kernel over the pixels asked for, its uniforms,
 * child descriptions, child pixels and gradient stops in buffers, the result read back into the caller's pixels.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <pthread.h>

#include "husk-tl-agsl.h"

void tl_log_line(const char *fmt, ...);

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static id<MTLDevice> g_dev;
static id<MTLCommandQueue> g_queue;
static NSMutableDictionary<NSString *, id> *g_cache;    /* MSL source -> pipeline, or NSNull when it did not compile */

static bool setup(void)
{
    if (g_queue) return true;
    g_dev = MTLCreateSystemDefaultDevice();
    if (!g_dev) return false;
    g_queue = [g_dev newCommandQueue];
    g_cache = [NSMutableDictionary new];
    return g_queue != nil;
}

void *agsl_pipeline(const char *msl, char *err, size_t errn)
{
    if (err && errn) err[0] = 0;
    if (!msl) return NULL;
    void *out = NULL;
    @autoreleasepool {
        pthread_mutex_lock(&g_lock);
        if (!setup()) {
            if (err) snprintf(err, errn, "no Metal device");
            pthread_mutex_unlock(&g_lock);
            return NULL;
        }
        NSString *src = [NSString stringWithUTF8String:msl];
        id cached = src ? g_cache[src] : nil;
        if (!cached && src) {
            NSError *e = nil;
            MTLCompileOptions *opt = [MTLCompileOptions new];
            id<MTLLibrary> lib = [g_dev newLibraryWithSource:src options:opt error:&e];
            id<MTLFunction> fn = lib ? [lib newFunctionWithName:@"husk_kernel"] : nil;
            id<MTLComputePipelineState> pso = fn ? [g_dev newComputePipelineStateWithFunction:fn error:&e] : nil;
            if (pso) {
                cached = pso;
                tl_log_line("agsl: a RuntimeShader runs on the GPU (%s)", g_dev.name.UTF8String);
            } else {
                cached = [NSNull null];
                const char *why = e ? e.localizedDescription.UTF8String : "no kernel";
                if (err) snprintf(err, errn, "%s", why ? why : "?");
                /* the source, so that what Metal did not take can be seen in the log */
                tl_log_line("agsl: Metal did not take this translation:\n%s", msl);
            }
            g_cache[src] = cached;
        }
        if (cached && cached != [NSNull null]) out = (__bridge void *)cached;   /* kept by the cache for good */
        else if (err && !err[0]) snprintf(err, errn, "did not compile before");
        pthread_mutex_unlock(&g_lock);
    }
    return out;
}

typedef struct { float m[6]; int32_t w, h, stride, pad; } husk_info;   /* struct HuskInfo in the Metal source */

bool agsl_run(void *pipeline, const float *u, int nu, const agsl_cdesc *c, int nc, const uint8_t *pix, size_t npix,
              const float *stops, int nstops, uint8_t *out, int w, int h, size_t stride, const float m[6])
{
    if (!pipeline || !out || w <= 0 || h <= 0) return false;
    bool ok = false;
    @autoreleasepool {
        pthread_mutex_lock(&g_lock);
        if (!setup()) { pthread_mutex_unlock(&g_lock); return false; }
        id<MTLComputePipelineState> pso = (__bridge id<MTLComputePipelineState>)pipeline;
        MTLResourceOptions shared = MTLResourceStorageModeShared;
        static const float zero[16];
        agsl_cdesc none;
        memset(&none, 0, sizeof(none));
        id<MTLBuffer> bu = [g_dev newBufferWithBytes:(nu > 0 && u ? (const void *)u : (const void *)zero) length:sizeof(float) * (size_t)(nu > 0 ? nu : 4) options:shared];
        id<MTLBuffer> bc = [g_dev newBufferWithBytes:(nc > 0 && c ? (const void *)c : (const void *)&none) length:sizeof(agsl_cdesc) * (size_t)(nc > 0 ? nc : 1) options:shared];
        id<MTLBuffer> bp = npix && pix ? [g_dev newBufferWithBytes:pix length:npix options:shared] : [g_dev newBufferWithLength:16 options:shared];
        id<MTLBuffer> bs = nstops > 0 && stops ? [g_dev newBufferWithBytes:stops length:sizeof(float) * 4 * (size_t)nstops options:shared]
                                               : [g_dev newBufferWithBytes:zero length:sizeof(zero) options:shared];
        size_t ostride = (size_t)w * 4;
        id<MTLBuffer> bo = [g_dev newBufferWithLength:ostride * (size_t)h options:shared];
        if (bu && bc && bp && bs && bo) {
            husk_info info;
            memcpy(info.m, m, sizeof(info.m));
            info.w = w; info.h = h; info.stride = w; info.pad = 0;
            id<MTLCommandBuffer> cmd = [g_queue commandBuffer];
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            [enc setComputePipelineState:pso];
            [enc setBuffer:bu offset:0 atIndex:0];
            [enc setBuffer:bc offset:0 atIndex:1];
            [enc setBuffer:bp offset:0 atIndex:2];
            [enc setBuffer:bs offset:0 atIndex:3];
            [enc setBuffer:bo offset:0 atIndex:4];
            [enc setBytes:&info length:sizeof(info) atIndex:5];
            MTLSize tg = MTLSizeMake(8, 8, 1);
            [enc dispatchThreadgroups:MTLSizeMake((NSUInteger)(w + 7) / 8, (NSUInteger)(h + 7) / 8, 1) threadsPerThreadgroup:tg];
            [enc endEncoding];
            [cmd commit];
            [cmd waitUntilCompleted];
            if (cmd.status == MTLCommandBufferStatusCompleted) {
                const uint8_t *src = bo.contents;
                for (int y = 0; y < h; y++) memcpy(out + (size_t)y * stride, src + (size_t)y * ostride, ostride);
                ok = true;
            } else {
                static int told;
                if (told++ < 3) tl_log_line("agsl: a RuntimeShader's GPU run failed: %s", cmd.error.localizedDescription.UTF8String ?: "?");
            }
        }
        pthread_mutex_unlock(&g_lock);
    }
    return ok;
}
