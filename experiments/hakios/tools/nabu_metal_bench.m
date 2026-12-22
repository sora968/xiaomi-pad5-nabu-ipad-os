// SPDX-License-Identifier: MIT
// Real-device Adreno 640 Metal A/B benchmark & bindfs hot-swap utility for Xiaomi Pad 5 (nabu).
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <errno.h>
#include <mach/mach_time.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>

typedef id (*create_device_fn)(io_service_t);
typedef unsigned (*all_native_fn)(void);

static double now_ms(void) {
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    uint64_t t = mach_absolute_time();
    return ((double)t * (double)tb.numer / (double)tb.denom) / 1e6;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

static void print_stats(const char *label, double *samples, int n, double cpu_avg_us) {
    if (n <= 0) return;
    double *sorted = (double *)malloc(sizeof(double) * (size_t)n);
    memcpy(sorted, samples, sizeof(double) * (size_t)n);
    qsort(sorted, (size_t)n, sizeof(double), cmp_double);
    double sum = 0.0;
    for (int i = 0; i < n; i++) sum += sorted[i];
    double avg = sum / n;
    double p50 = sorted[n / 2];
    double p95 = sorted[(int)((n - 1) * 0.95)];
    double p99 = sorted[(int)((n - 1) * 0.99)];
    double mx = sorted[n - 1];
    // 1% low FPS = 1000 / mean of worst 1% frames (at least 1 frame)
    int worst_k = n / 100;
    if (worst_k < 1) worst_k = 1;
    double worst_sum = 0.0;
    for (int i = n - worst_k; i < n; i++) worst_sum += sorted[i];
    double worst_avg = worst_sum / worst_k;
    double low1_fps = worst_avg > 0.0 ? 1000.0 / worst_avg : 0.0;
    double avg_fps = avg > 0.0 ? 1000.0 / avg : 0.0;
    printf("BENCH %-24s n=%3d avg=%6.3fms (%.1f FPS) p50=%6.3fms p95=%6.3fms p99=%6.3fms max=%6.3fms 1%%low=%.1f FPS cpu_enc=%.1fus\n",
           label, n, avg, avg_fps, p50, p95, p99, mx, low1_fps, cpu_avg_us);
    fflush(stdout);
    free(sorted);
}

static const char *kBenchShaderSource =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct VsOut {\n"
    "    float4 pos [[position]];\n"
    "    float2 uv;\n"
    "};\n"
    "struct DrawParams {\n"
    "    float4 color;\n"
    "    float depth;\n"
    "    float scale;\n"
    "    float2 offset;\n"
    "};\n"
    "vertex VsOut bench_vs(uint vid [[vertex_id]], constant DrawParams &p [[buffer(0)]]) {\n"
    "    float2 corners[6] = {\n"
    "        float2(-1.0, -1.0), float2( 1.0, -1.0), float2(-1.0,  1.0),\n"
    "        float2(-1.0,  1.0), float2( 1.0, -1.0), float2( 1.0,  1.0)\n"
    "    };\n"
    "    VsOut o;\n"
    "    float2 xy = corners[vid % 6] * p.scale + p.offset;\n"
    "    o.pos = float4(xy, p.depth, 1.0);\n"
    "    o.uv = xy * 0.5 + 0.5;\n"
    "    return o;\n"
    "}\n"
    "fragment float4 bench_fs(VsOut in [[stage_in]], constant DrawParams &p [[buffer(0)]]) {\n"
    "    float4 c = p.color;\n"
    "    // Mild ALU work so fragment overdraw cost is clearly measurable for LRZ A/B\n"
    "    float v = in.uv.x * 0.37 + in.uv.y * 0.63;\n"
    "    for (int i = 0; i < 8; i++) {\n"
    "        v = fract(sin(v * 12.9898 + float(i) * 0.13) * 43758.5453);\n"
    "    }\n"
    "    return float4(c.rgb + v * 0.0001, c.a);\n"
    "}\n";

typedef struct {
    float color[4];
    float depth;
    float scale;
    float offset[2];
} DrawParams;

static int run_bind_mount(const char *src, const char *dst, int use_union) {
    int flags = MNT_RDONLY | (use_union ? MNT_UNION : 0);
    int rc = mount("bindfs", dst, flags, (void *)src);
    if (rc != 0) {
        printf("BIND_MOUNT FAIL src=%s dst=%s union=%d errno=%d (%s)\n", src, dst, use_union, errno, strerror(errno));
        return 1;
    }
    printf("BIND_MOUNT OK src=%s dst=%s union=%d\n", src, dst, use_union);
    return 0;
}

static int run_unmount(const char *dst) {
    int rc = unmount(dst, MNT_FORCE);
    if (rc != 0) {
        printf("UNMOUNT FAIL dst=%s errno=%d (%s)\n", dst, errno, strerror(errno));
        return 1;
    }
    printf("UNMOUNT OK dst=%s\n", dst);
    return 0;
}

static int run_bench(const char *dylib_path, int frames) {
    @autoreleasepool {
        printf("=== NABU METAL BENCH dylib=%s frames=%d ===\n", dylib_path, frames);
        double t0 = now_ms();
        void *h = dlopen(dylib_path, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            printf("ERR dlopen(%s): %s\n", dylib_path, dlerror());
            return 2;
        }
        create_device_fn create_fn = (create_device_fn)dlsym(h, "hackios001_create_device");
        all_native_fn native_fn = (all_native_fn)dlsym(h, "hackios012_all_native");
        if (!create_fn || !native_fn) {
            printf("ERR dlsym missing: create=%p native=%p\n", (void *)create_fn, (void *)native_fn);
            return 3;
        }
        unsigned native_ver = native_fn();
        io_service_t port = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("AGXAccelerator"));
        if (!port) {
            printf("ERR AGXAccelerator service not found\n");
            return 4;
        }
        id<MTLDevice> dev = create_fn(port);
        IOObjectRelease(port);
        if (!dev) {
            printf("ERR hackios001_create_device returned nil\n");
            return 5;
        }
        printf("DEVICE OK name=%s all_native=%u init=%.2fms\n",
               [dev name] ? [[dev name] UTF8String] : "(nil)", native_ver, now_ms() - t0);
        fflush(stdout);

        id<MTLCommandQueue> queue = [dev newCommandQueue];
        if (!queue) {
            printf("ERR newCommandQueue nil\n");
            return 6;
        }

        // 1. Shader compile cold + warm
        NSError *err = nil;
        double tc0 = now_ms();
        NSString *src = [NSString stringWithUTF8String:kBenchShaderSource];
        id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&err];
        double tc_lib = now_ms() - tc0;
        if (!lib) {
            printf("WARN newLibraryWithSource failed (%.2fms): %s — running blit/clear-only fallback\n",
                   tc_lib, err ? [[err localizedDescription] UTF8String] : "unknown");
        } else {
            printf("SHADER_LIB OK compile=%.2fms\n", tc_lib);
        }

        id<MTLFunction> vs = lib ? [lib newFunctionWithName:@"bench_vs"] : nil;
        id<MTLFunction> fs = lib ? [lib newFunctionWithName:@"bench_fs"] : nil;

        id<MTLRenderPipelineState> psoDepth = nil;
        id<MTLRenderPipelineState> psoSrgb = nil;
        id<MTLDepthStencilState> dssLess = nil;

        if (vs && fs) {
            MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
            pd.vertexFunction = vs;
            pd.fragmentFunction = fs;
            pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
            double tp0 = now_ms();
            psoDepth = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
            double tp_cold = now_ms() - tp0;
            if (!psoDepth) {
                printf("ERR psoDepth failed: %s\n", err ? [[err localizedDescription] UTF8String] : "nil");
                return 7;
            }
            double tp1 = now_ms();
            id<MTLRenderPipelineState> psoWarm = [dev newRenderPipelineStateWithDescriptor:pd error:&err];
            double tp_warm = now_ms() - tp1;
            [psoWarm release];
            printf("PIPELINE_COMPILE cold=%.2fms warm=%.2fms\n", tp_cold, tp_warm);

            // sRGB blended PSO
            MTLRenderPipelineDescriptor *ps = [[MTLRenderPipelineDescriptor alloc] init];
            ps.vertexFunction = vs;
            ps.fragmentFunction = fs;
            ps.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm_sRGB;
            ps.colorAttachments[0].blendingEnabled = YES;
            ps.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
            ps.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            ps.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
            ps.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            psoSrgb = [dev newRenderPipelineStateWithDescriptor:ps error:&err];
            if (!psoSrgb) {
                printf("WARN psoSrgb failed: %s\n", err ? [[err localizedDescription] UTF8String] : "nil");
            }
            [pd release];
            [ps release];

            MTLDepthStencilDescriptor *dd = [[MTLDepthStencilDescriptor alloc] init];
            dd.depthCompareFunction = MTLCompareFunctionLess;
            dd.depthWriteEnabled = YES;
            dssLess = [dev newDepthStencilStateWithDescriptor:dd];
            [dd release];
        }

        // Allocate textures & buffers
        MTLTextureDescriptor *tdColor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:1024 height:1024 mipmapped:NO];
        tdColor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        tdColor.storageMode = MTLStorageModeShared;
        id<MTLTexture> texColor = [dev newTextureWithDescriptor:tdColor];

        MTLTextureDescriptor *tdDepth = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:1024 height:1024 mipmapped:NO];
        tdDepth.usage = MTLTextureUsageRenderTarget;
        tdDepth.storageMode = MTLStorageModePrivate;
        id<MTLTexture> texDepth = [dev newTextureWithDescriptor:tdDepth];

        MTLTextureDescriptor *tdSrgb = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB width:1600 height:2560 mipmapped:NO];
        tdSrgb.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        tdSrgb.storageMode = MTLStorageModePrivate;
        id<MTLTexture> texSrgb = [dev newTextureWithDescriptor:tdSrgb];

        MTLTextureDescriptor *tdReadback = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:1600 height:2560 mipmapped:NO];
        tdReadback.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        tdReadback.storageMode = MTLStorageModeShared;
        id<MTLTexture> texReadback = [dev newTextureWithDescriptor:tdReadback];

        // Pre-fill constant buffers for front occluder + 32 occluded quads
        id<MTLBuffer> bufFront = [dev newBufferWithLength:sizeof(DrawParams) options:MTLResourceStorageModeShared];
        DrawParams pf = {{1.0f, 0.0f, 0.0f, 1.0f}, 0.1f, 1.0f, {0.0f, 0.0f}};
        memcpy([bufFront contents], &pf, sizeof(pf));

        id<MTLBuffer> bufBack[32];
        for (int i = 0; i < 32; i++) {
            bufBack[i] = [dev newBufferWithLength:sizeof(DrawParams) options:MTLResourceStorageModeShared];
            DrawParams pb = {{0.0f, 1.0f, 0.0f, 1.0f}, 0.3f + 0.02f * i, 1.0f, {0.0f, 0.0f}};
            memcpy([bufBack[i] contents], &pb, sizeof(pb));
        }

        double *samples = (double *)malloc(sizeof(double) * (size_t)(frames > 240 ? frames : 240));

        // 2. Depth Overdraw / LRZ Benchmark (1024x1024, 1 occluder + 32 occluded quads)
        if (psoDepth && dssLess && texColor && texDepth) {
            double cpu_sum_us = 0.0;
            // Warmup 3 frames
            for (int f = -3; f < frames; f++) {
                @autoreleasepool {
                    double f0 = now_ms();
                    id<MTLCommandBuffer> cb = [queue commandBuffer];
                    MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                    rpd.colorAttachments[0].texture = texColor;
                    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
                    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
                    rpd.depthAttachment.texture = texDepth;
                    rpd.depthAttachment.loadAction = MTLLoadActionClear;
                    rpd.depthAttachment.storeAction = MTLStoreActionDontCare;
                    rpd.depthAttachment.clearDepth = 1.0;

                    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
                    [enc setRenderPipelineState:psoDepth];
                    [enc setDepthStencilState:dssLess];
                    [enc setVertexBuffer:bufFront offset:0 atIndex:0];
                    [enc setFragmentBuffer:bufFront offset:0 atIndex:0];
                    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
                    for (int i = 0; i < 32; i++) {
                        [enc setVertexBuffer:bufBack[i] offset:0 atIndex:0];
                        [enc setFragmentBuffer:bufBack[i] offset:0 atIndex:0];
                        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
                    }
                    [enc endEncoding];
                    double f_enc = now_ms() - f0;
                    [cb commit];
                    [cb waitUntilCompleted];
                    double dt = now_ms() - f0;
                    if (f >= 0) {
                        samples[f] = dt;
                        cpu_sum_us += f_enc * 1000.0;
                    }
                }
            }
            uint8_t px[4] = {0, 0, 0, 0};
            [texColor getBytes:px bytesPerRow:1024 * 4 fromRegion:MTLRegionMake2D(512, 512, 1, 1) mipmapLevel:0];
            // BGRA8Unorm for red (1,0,0,1) => B=0, G=0, R=255, A=255
            int ok = (px[2] >= 250 && px[1] <= 5 && px[0] <= 5 && px[3] >= 250);
            printf("PIXEL_CHECK lrz_overdraw BGRA=(%u,%u,%u,%u) pass=%d\n", px[0], px[1], px[2], px[3], ok);
            print_stats("lrz_overdraw_32x_1024", samples, frames, cpu_sum_us / frames);
        }

        // 3. sRGB Native-Res (1600x2560) UBWC Blended Compositing Benchmark
        if (psoSrgb && texSrgb && texReadback) {
            id<MTLBuffer> bufBlend = [dev newBufferWithLength:sizeof(DrawParams) options:MTLResourceStorageModeShared];
            DrawParams pl = {{0.25f, 0.5f, 0.75f, 0.5f}, 0.0f, 1.0f, {0.0f, 0.0f}};
            memcpy([bufBlend contents], &pl, sizeof(pl));

            double cpu_sum_us = 0.0;
            for (int f = -3; f < frames; f++) {
                double f0 = now_ms();
                id<MTLCommandBuffer> cb = [queue commandBuffer];
                MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                rpd.colorAttachments[0].texture = texSrgb;
                rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
                rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.1, 0.2, 0.3, 1.0);
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
                [enc setRenderPipelineState:psoSrgb];
                [enc setVertexBuffer:bufBlend offset:0 atIndex:0];
                [enc setFragmentBuffer:bufBlend offset:0 atIndex:0];
                for (int i = 0; i < 8; i++) {
                    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
                }
                [enc endEncoding];
                double f_enc = now_ms() - f0;
                [cb commit];
                [cb waitUntilCompleted];
                double dt = now_ms() - f0;
                if (f >= 0) {
                    samples[f] = dt;
                    cpu_sum_us += f_enc * 1000.0;
                }
            }
            // Copy 1x1 pixel out via blit to verify sRGB render produced non-zero output
            id<MTLCommandBuffer> cbCopy = [queue commandBuffer];
            id<MTLBlitCommandEncoder> blit = [cbCopy blitCommandEncoder];
            [blit copyFromTexture:texSrgb sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(800, 1280, 0)
                       sourceSize:MTLSizeMake(1, 1, 1) toTexture:texReadback destinationSlice:0 destinationLevel:0
                destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
            [cbCopy commit];
            [cbCopy waitUntilCompleted];
            uint8_t spx[4] = {0, 0, 0, 0};
            [texReadback getBytes:spx bytesPerRow:1600 * 4 fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
            printf("PIXEL_CHECK srgb_ubwc_1600x2560 BGRA=(%u,%u,%u,%u) nonzero=%d\n",
                   spx[0], spx[1], spx[2], spx[3], (spx[0] | spx[1] | spx[2]) != 0);
            print_stats("srgb_ubwc_8x_1600x2560", samples, frames, cpu_sum_us / frames);
            [bufBlend release];
        }

        // 4. Multi-Pass / 64 Draws per Frame (Cross-pass static skip + H022 hot path)
        if (psoDepth && dssLess && texColor && texDepth) {
            double cpu_sum_us = 0.0;
            for (int f = -3; f < frames; f++) {
                double f0 = now_ms();
                id<MTLCommandBuffer> cb = [queue commandBuffer];
                for (int pass = 0; pass < 4; pass++) {
                    MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                    rpd.colorAttachments[0].texture = texColor;
                    rpd.colorAttachments[0].loadAction = (pass == 0) ? MTLLoadActionClear : MTLLoadActionLoad;
                    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.05, 0.05, 0.05, 1.0);
                    rpd.depthAttachment.texture = texDepth;
                    rpd.depthAttachment.loadAction = (pass == 0) ? MTLLoadActionClear : MTLLoadActionLoad;
                    rpd.depthAttachment.storeAction = MTLStoreActionStore;
                    rpd.depthAttachment.clearDepth = 1.0;
                    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
                    [enc setRenderPipelineState:psoDepth];
                    [enc setDepthStencilState:dssLess];
                    for (int d = 0; d < 16; d++) {
                        id<MTLBuffer> b = (d == 0) ? bufFront : bufBack[d % 32];
                        [enc setVertexBuffer:b offset:0 atIndex:0];
                        [enc setFragmentBuffer:b offset:0 atIndex:0];
                        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
                    }
                    [enc endEncoding];
                }
                double f_enc = now_ms() - f0;
                [cb commit];
                [cb waitUntilCompleted];
                double dt = now_ms() - f0;
                if (f >= 0) {
                    samples[f] = dt;
                    cpu_sum_us += f_enc * 1000.0;
                }
            }
            print_stats("multipass_4x16_draws", samples, frames, cpu_sum_us / frames);
        }

        // 5. Pipelined 120Hz Pacing Stress (240 frames, max 3 in-flight via semaphore)
        if (psoDepth && dssLess && texColor && texDepth) {
            int n240 = frames < 120 ? 120 : 240;
            dispatch_semaphore_t inflight = dispatch_semaphore_create(3);
            double cpu_sum_us = 0.0;
            double prev = now_ms();
            for (int f = -6; f < n240; f++) {
                @autoreleasepool {
                    dispatch_semaphore_wait(inflight, DISPATCH_TIME_FOREVER);
                    double f0 = now_ms();
                    id<MTLCommandBuffer> cb = [queue commandBuffer];
                    MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                    rpd.colorAttachments[0].texture = texColor;
                    rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
                    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                    rpd.colorAttachments[0].clearColor = MTLClearColorMake(0.1, 0.1, 0.1, 1.0);
                    rpd.depthAttachment.texture = texDepth;
                    rpd.depthAttachment.loadAction = MTLLoadActionClear;
                    rpd.depthAttachment.storeAction = MTLStoreActionDontCare;
                    rpd.depthAttachment.clearDepth = 1.0;
                    id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
                    [enc setRenderPipelineState:psoDepth];
                    [enc setDepthStencilState:dssLess];
                    [enc setVertexBuffer:bufFront offset:0 atIndex:0];
                    [enc setFragmentBuffer:bufFront offset:0 atIndex:0];
                    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
                    for (int d = 0; d < 8; d++) {
                        [enc setVertexBuffer:bufBack[d] offset:0 atIndex:0];
                        [enc setFragmentBuffer:bufBack[d] offset:0 atIndex:0];
                        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
                    }
                    [enc endEncoding];
                    double f_enc = now_ms() - f0;
                    [cb addCompletedHandler:^(id<MTLCommandBuffer> c) {
                        (void)c;
                        dispatch_semaphore_signal(inflight);
                    }];
                    [cb commit];
                    double now = now_ms();
                    if (f >= 0) {
                        samples[f] = now - prev;
                        cpu_sum_us += f_enc * 1000.0;
                    }
                    prev = now;
                }
            }
            // Drain 3 in-flight
            for (int i = 0; i < 3; i++) dispatch_semaphore_wait(inflight, DISPATCH_TIME_FOREVER);
            for (int i = 0; i < 3; i++) dispatch_semaphore_signal(inflight);
            dispatch_release(inflight);
            print_stats("pipelined_3x_pacing", samples, n240, cpu_sum_us / n240);
        }

        free(samples);
        for (int i = 0; i < 32; i++) [bufBack[i] release];
        [bufFront release];
        [texReadback release];
        [texSrgb release];
        [texDepth release];
        [texColor release];
        if (dssLess) [dssLess release];
        if (psoSrgb) [psoSrgb release];
        if (psoDepth) [psoDepth release];
        if (fs) [fs release];
        if (vs) [vs release];
        if (lib) [lib release];
        [queue release];
        [dev release];
        printf("=== BENCH DONE ===\n");
        return 0;
    }
}

int main(int argc, char **argv) {
    if (argc >= 4 && strcmp(argv[1], "--bind-mount") == 0) {
        int use_union = (argc >= 5 && strcmp(argv[4], "union") == 0);
        return run_bind_mount(argv[2], argv[3], use_union);
    }
    if (argc >= 3 && strcmp(argv[1], "--unmount") == 0) {
        return run_unmount(argv[2]);
    }
    if (argc >= 3 && strcmp(argv[1], "--bench") == 0) {
        int frames = (argc >= 4) ? atoi(argv[3]) : 60;
        if (frames < 10) frames = 10;
        if (frames > 240) frames = 240;
        return run_bench(argv[2], frames);
    }
    printf("Usage:\n"
           "  %s --bench <path/to/libhackios001-metal.dylib> [frames=60]\n"
           "  %s --bind-mount <source_dir> <target_dir> [union]\n"
           "  %s --unmount <target_dir>\n",
           argv[0], argv[0], argv[0]);
    return 1;
}
