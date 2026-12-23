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

#include "hakios-metal/hakios_metal.h"
#include "fixtures/tri_pos_vs_bc.hpp"
#include "fixtures/tri_color_fs_bc.hpp"

using hakios::metal::kernels::tri_pos_vs_bc;
using hakios::metal::kernels::tri_color_fs_bc;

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

static void print_stats(const char *label, const double *wall, const double *gpu, int n, double cpu_avg_us) {
    if (n <= 0) return;
    double *sw = (double *)malloc(sizeof(double) * (size_t)n);
    double *sg = (double *)malloc(sizeof(double) * (size_t)n);
    memcpy(sw, wall, sizeof(double) * (size_t)n);
    memcpy(sg, gpu, sizeof(double) * (size_t)n);
    qsort(sw, (size_t)n, sizeof(double), cmp_double);
    qsort(sg, (size_t)n, sizeof(double), cmp_double);
    double sum_w = 0.0, sum_g = 0.0;
    for (int i = 0; i < n; i++) {
        sum_w += sw[i];
        sum_g += sg[i];
    }
    double avg_w = sum_w / n, avg_g = sum_g / n;
    double p50_w = sw[n / 2];
    double p95_w = sw[(int)((n - 1) * 0.95)];
    double p99_w = sw[(int)((n - 1) * 0.99)];
    double max_w = sw[n - 1];
    double p99_g = sg[(int)((n - 1) * 0.99)];
    int worst_k = n / 100;
    if (worst_k < 1) worst_k = 1;
    double worst_sum = 0.0;
    for (int i = n - worst_k; i < n; i++) worst_sum += sw[i];
    double low1_fps = (worst_sum > 0.0) ? (1000.0 * worst_k / worst_sum) : 0.0;
    double avg_fps = (avg_w > 0.0) ? (1000.0 / avg_w) : 0.0;
    printf("BENCH %-24s n=%3d wall_avg=%6.3fms (%.1f FPS) p50=%6.3f p95=%6.3f p99=%6.3f max=%6.3f 1%%low=%6.1f FPS | gpu_avg=%6.3fms gpu_p99=%6.3fms | cpu_enc=%6.1fus\n",
           label, n, avg_w, avg_fps, p50_w, p95_w, p99_w, max_w, low1_fps, avg_g, p99_g, cpu_avg_us);
    fflush(stdout);
    free(sw);
    free(sg);
}

struct Api {
    decltype(&hakios_metal_error) error;
    decltype(&hakios_metal_open) open;
    decltype(&hakios_metal_close) close;
    decltype(&hakios_metal_gpu_id) gpu_id;
    decltype(&hakios_metal_has_compiler) has_compiler;
    decltype(&hakios_metal_compiler_build) compiler_build;
    decltype(&hakios_metal_draw_stats) draw_stats;
    decltype(&hakios_metal_buffer_new) buffer_new;
    decltype(&hakios_metal_buffer_free) buffer_free;
    decltype(&hakios_metal_buffer_contents) buffer_contents;
    decltype(&hakios_metal_texture_new) texture_new;
    decltype(&hakios_metal_texture_new_compressed) texture_new_compressed;
    decltype(&hakios_metal_texture_free) texture_free;
    decltype(&hakios_metal_texture_set_gpu_only) texture_set_gpu_only;
    decltype(&hakios_metal_texture_read) texture_read;
    decltype(&hakios_metal_texture_origin) texture_origin;
    decltype(&hakios_metal_program_new_bitcode) program_new_bitcode;
    decltype(&hakios_metal_program_free) program_free;
    decltype(&hakios_metal_program_set_vertex_attribute) program_set_vertex_attribute;
    decltype(&hakios_metal_program_set_vertex_layout) program_set_vertex_layout;
    decltype(&hakios_metal_program_set_blend) program_set_blend;
    decltype(&hakios_metal_queue_new) queue_new;
    decltype(&hakios_metal_queue_free) queue_free;
    decltype(&hakios_metal_cb_new) cb_new;
    decltype(&hakios_metal_cb_free) cb_free;
    decltype(&hakios_metal_cb_set_profile) cb_set_profile;
    decltype(&hakios_metal_cb_draw) cb_draw;
    decltype(&hakios_metal_cb_blit) cb_blit;
    decltype(&hakios_metal_cb_commit) cb_commit;
    decltype(&hakios_metal_cb_wait) cb_wait;
    decltype(&hakios_metal_cb_status) cb_status;
    decltype(&hakios_metal_cb_error) cb_error;
    decltype(&hakios_metal_cb_gpu_nanoseconds) cb_gpu_nanoseconds;
    decltype(&hakios_metal_cb_gmem_counts) cb_gmem_counts;
    decltype(&hakios_metal_cb_set_gmem_binning) cb_set_gmem_binning;
    decltype(&hakios_metal_cb_binned_passes) cb_binned_passes;
    decltype(&hakios_metal_cb_set_gmem) cb_set_gmem;
    int (*ubwc_reset_probe)(hakios_metal_texture *, hakios_metal_device *);
};

template <typename T>
static bool load_sym(void *h, const char *name, T &out) {
    void *p = dlsym(h, name);
    if (!p) {
        printf("ERR missing symbol %s\n", name);
        return false;
    }
    out = reinterpret_cast<T>(p);
    return true;
}

static bool load_api(void *h, Api &a) {
    return load_sym(h, "hakios_metal_error", a.error) &&
           load_sym(h, "hakios_metal_open", a.open) &&
           load_sym(h, "hakios_metal_close", a.close) &&
           load_sym(h, "hakios_metal_gpu_id", a.gpu_id) &&
           load_sym(h, "hakios_metal_has_compiler", a.has_compiler) &&
           load_sym(h, "hakios_metal_compiler_build", a.compiler_build) &&
           load_sym(h, "hakios_metal_draw_stats", a.draw_stats) &&
           load_sym(h, "hakios_metal_buffer_new", a.buffer_new) &&
           load_sym(h, "hakios_metal_buffer_free", a.buffer_free) &&
           load_sym(h, "hakios_metal_buffer_contents", a.buffer_contents) &&
           load_sym(h, "hakios_metal_texture_new", a.texture_new) &&
           load_sym(h, "hakios_metal_texture_new_compressed", a.texture_new_compressed) &&
           load_sym(h, "hakios_metal_texture_free", a.texture_free) &&
           load_sym(h, "hakios_metal_texture_set_gpu_only", a.texture_set_gpu_only) &&
           load_sym(h, "hakios_metal_texture_read", a.texture_read) &&
           load_sym(h, "hakios_metal_texture_origin", a.texture_origin) &&
           load_sym(h, "hakios_metal_program_new_bitcode", a.program_new_bitcode) &&
           load_sym(h, "hakios_metal_program_free", a.program_free) &&
           load_sym(h, "hakios_metal_program_set_vertex_attribute", a.program_set_vertex_attribute) &&
           load_sym(h, "hakios_metal_program_set_vertex_layout", a.program_set_vertex_layout) &&
           load_sym(h, "hakios_metal_program_set_blend", a.program_set_blend) &&
           load_sym(h, "hakios_metal_queue_new", a.queue_new) &&
           load_sym(h, "hakios_metal_queue_free", a.queue_free) &&
           load_sym(h, "hakios_metal_cb_new", a.cb_new) &&
           load_sym(h, "hakios_metal_cb_free", a.cb_free) &&
           load_sym(h, "hakios_metal_cb_set_profile", a.cb_set_profile) &&
           load_sym(h, "hakios_metal_cb_draw", a.cb_draw) &&
           load_sym(h, "hakios_metal_cb_blit", a.cb_blit) &&
           load_sym(h, "hakios_metal_cb_commit", a.cb_commit) &&
           load_sym(h, "hakios_metal_cb_wait", a.cb_wait) &&
           load_sym(h, "hakios_metal_cb_status", a.cb_status) &&
           load_sym(h, "hakios_metal_cb_error", a.cb_error) &&
           load_sym(h, "hakios_metal_cb_gpu_nanoseconds", a.cb_gpu_nanoseconds) &&
           load_sym(h, "hakios_metal_cb_gmem_counts", a.cb_gmem_counts);
    // Optional newer diagnostic symbols (safe with older dylibs too)
}

static void load_optional_api(void *h, Api &a) {
    a.cb_set_gmem_binning = reinterpret_cast<decltype(a.cb_set_gmem_binning)>(dlsym(h, "hakios_metal_cb_set_gmem_binning"));
    a.cb_binned_passes = reinterpret_cast<decltype(a.cb_binned_passes)>(dlsym(h, "hakios_metal_cb_binned_passes"));
    a.cb_set_gmem = reinterpret_cast<decltype(a.cb_set_gmem)>(dlsym(h, "hakios_metal_cb_set_gmem"));
    a.ubwc_reset_probe = reinterpret_cast<decltype(a.ubwc_reset_probe)>(dlsym(h, "hackios053_ubwc_reset_probe"));
}

typedef struct {
    float pos[4];
    float col[4];
} Vertex;

static void fill_quad(Vertex *v, float z, float r, float g, float b, float a) {
    const float xy[6][2] = {
        {-1.0f, -1.0f}, { 1.0f, -1.0f}, {-1.0f,  1.0f},
        {-1.0f,  1.0f}, { 1.0f, -1.0f}, { 1.0f,  1.0f},
    };
    for (int i = 0; i < 6; i++) {
        v[i].pos[0] = xy[i][0]; v[i].pos[1] = xy[i][1]; v[i].pos[2] = z; v[i].pos[3] = 1.0f;
        v[i].col[0] = r; v[i].col[1] = g; v[i].col[2] = b; v[i].col[3] = a;
    }
}

static void fill_rect_quad(Vertex *v, float x0, float y0, float x1, float y1, float z, float r, float g, float b, float a) {
    const float xy[6][2] = {
        {x0, y0}, {x1, y0}, {x0, y1},
        {x0, y1}, {x1, y0}, {x1, y1},
    };
    for (int i = 0; i < 6; i++) {
        v[i].pos[0] = xy[i][0]; v[i].pos[1] = xy[i][1]; v[i].pos[2] = z; v[i].pos[3] = 1.0f;
        v[i].col[0] = r; v[i].col[1] = g; v[i].col[2] = b; v[i].col[3] = a;
    }
}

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

static int run_sys_check(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) {
            printf("SYS_CHECK FAIL: MTLCreateSystemDefaultDevice returned nil\n");
            return 1;
        }
        printf("SYS_CHECK OK name=%s maxBuf=%llu\n",
               [dev name] ? [[dev name] UTF8String] : "(nil)",
               (unsigned long long)[dev maxBufferLength]);
        return 0;
    }
}

static void pacing_cb(hakios_metal_cb *cb, void *ctx) {
    (void)cb;
    dispatch_semaphore_signal((dispatch_semaphore_t)ctx);
}

static int run_bench(const char *dylib_path, int frames, int use_binning) {
    printf("=== NABU METAL BENCH dylib=%s frames=%d binning=%d ===\n", dylib_path, frames, use_binning);
    fflush(stdout);
    double t0 = now_ms();
    void *h = dlopen(dylib_path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        printf("ERR dlopen(%s): %s\n", dylib_path, dlerror());
        return 2;
    }
    Api api{};
    if (!load_api(h, api)) return 3;
    load_optional_api(h, api);

    hakios_metal_device *dev = api.open();
    if (!dev) {
        printf("ERR hakios_metal_open failed: %s\n", api.error());
        return 4;
    }
    printf("DEVICE OK chip=0x%llx has_compiler=%d build=%s open=%.2fms\n",
           (unsigned long long)api.gpu_id(dev), api.has_compiler(), api.compiler_build(), now_ms() - t0);
    fflush(stdout);

    hakios_metal_queue *q = api.queue_new(dev);
    if (!q) {
        printf("ERR queue_new: %s\n", api.error());
        return 5;
    }

    // 1. Compile AIR vertex + fragment shader (cold + warm cache test)
    double tc0 = now_ms();
    hakios_metal_program *prog = api.program_new_bitcode(
        tri_pos_vs_bc, sizeof(tri_pos_vs_bc),
        tri_color_fs_bc, sizeof(tri_color_fs_bc),
        80 /* BGRA8Unorm */);
    double tc_cold = now_ms() - tc0;
    if (!prog) {
        printf("ERR program_new_bitcode(BGRA8): %s\n", api.error());
        return 6;
    }
    double tc1 = now_ms();
    hakios_metal_program *progWarm = api.program_new_bitcode(
        tri_pos_vs_bc, sizeof(tri_pos_vs_bc),
        tri_color_fs_bc, sizeof(tri_color_fs_bc),
        80);
    double tc_warm = now_ms() - tc1;
    if (progWarm) api.program_free(progWarm);
    printf("SHADER_COMPILE cold=%.3fms warm=%.3fms\n", tc_cold, tc_warm);

    // Vertex descriptor: attr0=Float4(31) @ 0, attr1=Float4(31) @ 16, stride=32, PerVertex(1)
    api.program_set_vertex_attribute(prog, 0, 31, 0, 0);
    api.program_set_vertex_attribute(prog, 1, 31, 16, 0);
    api.program_set_vertex_layout(prog, 0, sizeof(Vertex), 1, 1);

    hakios_metal_program *progSrgb = api.program_new_bitcode(
        tri_pos_vs_bc, sizeof(tri_pos_vs_bc),
        tri_color_fs_bc, sizeof(tri_color_fs_bc),
        81 /* BGRA8Unorm_sRGB */);
    if (progSrgb) {
        api.program_set_vertex_attribute(progSrgb, 0, 31, 0, 0);
        api.program_set_vertex_attribute(progSrgb, 1, 31, 16, 0);
        api.program_set_vertex_layout(progSrgb, 0, sizeof(Vertex), 1, 1);
        // SrcAlpha / OneMinusSrcAlpha blend (Add=0, SrcAlpha=4, OneMinusSrcAlpha=5, One=1)
        api.program_set_blend(progSrgb, 1, 0, 0, 4, 5, 1, 5, 0xf);
    }

    // Check sRGB UBWC support explicitly
    hakios_metal_texture *texSrgbUbwc = api.texture_new_compressed(dev, 81 /* BGRA8Unorm_sRGB */, 1600, 2560, 5 /* Read|RT */);
    int srgb_ubwc_ok = (texSrgbUbwc != nullptr);
    printf("FEATURE srgb_ubwc_1600x2560=%d (%s)\n", srgb_ubwc_ok, srgb_ubwc_ok ? "UBWC_ACTIVE" : api.error());
    hakios_metal_texture *texSrgb = texSrgbUbwc;
    if (!texSrgb) {
        texSrgb = api.texture_new(dev, 2 /* 2D */, 81, 1600, 2560, 5);
    }
    hakios_metal_texture *texSrgbRead = api.texture_new(dev, 2, 81, 1600, 2560, 5);

    hakios_metal_texture *texColor = api.texture_new(dev, 2, 80, 1024, 1024, 5);
    hakios_metal_texture *texColor2 = api.texture_new(dev, 2, 80, 1024, 1024, 5);
    hakios_metal_texture *texDepth = api.texture_new(dev, 2, 252 /* Depth32Float */, 1024, 1024, 4 /* RT */);
    if (texDepth) api.texture_set_gpu_only(texDepth, 1);

    // Build vertex buffers: 1 front red quad at z=0.1, 64 occluded green quads at z=0.25..0.95
    hakios_metal_buffer *vbFront = api.buffer_new(dev, sizeof(Vertex) * 6);
    fill_quad((Vertex *)api.buffer_contents(vbFront), 0.10f, 1.0f, 0.0f, 0.0f, 1.0f);

    const int kOverdraw = 64;
    hakios_metal_buffer *vbBack = api.buffer_new(dev, sizeof(Vertex) * 6 * kOverdraw);
    Vertex *bv = (Vertex *)api.buffer_contents(vbBack);
    for (int i = 0; i < kOverdraw; i++) {
        fill_quad(bv + i * 6, 0.25f + 0.01f * i, 0.0f, 1.0f, 0.0f, 1.0f);
    }

    hakios_metal_buffer *vbBlend = api.buffer_new(dev, sizeof(Vertex) * 6);
    fill_quad((Vertex *)api.buffer_contents(vbBlend), 0.0f, 0.25f, 0.50f, 0.75f, 0.50f);

    int maxN = frames > 180 ? frames : 180;
    double *wall = (double *)malloc(sizeof(double) * (size_t)maxN);
    double *gpu = (double *)malloc(sizeof(double) * (size_t)maxN);
    uint64_t ds[13] = {};

    // 2. Depth Overdraw / Hardware LRZ (1024x1024, 1 front + 64 occluded full-screen quads)
    if (texColor && texDepth) {
        api.draw_stats(ds); // reset
        double cpu_sum = 0.0;
        unsigned gmem_passes = 0, gmem_tiles = 0;
        for (int f = -8; f < frames; f++) {
            double f0 = now_ms();
            hakios_metal_cb *cb = api.cb_new(q);
            api.cb_set_profile(cb, 1);
            hakios_metal_render_pass pass{};
            pass.color0 = texColor;
            pass.load_action = 2;  // Clear
            pass.store_action = 1; // Store
            pass.clear_color[2] = 1.0; pass.clear_color[3] = 1.0;
            pass.depth = texDepth;
            pass.depth_load_action = 2;  // Clear
            pass.depth_store_action = 0; // DontCare
            pass.clear_depth = 1.0;
            pass.depth_state_set = 1;
            pass.depth_compare = 1; // MTLCompareFunctionLess
            pass.depth_write = 1;

            uint64_t zero = 0;
            hakios_metal_buffer *b0 = vbFront;
            int rc = api.cb_draw(cb, prog, &pass, nullptr, nullptr, 3 /* Triangle */, 0, 6, 1, &b0, &zero, 1, nullptr, nullptr, 0);
            if (rc != 0) {
                printf("ERR lrz draw0: %s\n", api.error());
                return 7;
            }
            pass.load_action = 1; // Load (same pass continuation)
            pass.depth_load_action = 1;
            for (int i = 0; i < kOverdraw; i++) {
                uint64_t off = (uint64_t)i * 6 * sizeof(Vertex);
                hakios_metal_buffer *bi = vbBack;
                api.cb_draw(cb, prog, &pass, nullptr, nullptr, 3, 0, 6, 1, &bi, &off, 1, nullptr, nullptr, 0);
            }
            double f_enc = now_ms() - f0;
            api.cb_commit(cb, nullptr, nullptr);
            api.cb_wait(cb);
            double dt = now_ms() - f0;
            if (api.cb_status(cb) != HAKIOS_METAL_COMPLETED) {
                printf("ERR lrz cb failed: %s\n", api.cb_error(cb));
                return 8;
            }
            if (f == 0) api.cb_gmem_counts(cb, &gmem_passes, &gmem_tiles);
            double g_ms = (double)api.cb_gpu_nanoseconds(cb) / 1e6;
            api.cb_free(cb);
            if (f >= 0) {
                wall[f] = dt;
                gpu[f] = g_ms;
                cpu_sum += f_enc * 1000.0;
            }
        }
        api.draw_stats(ds);
        uint8_t px[4] = {};
        api.texture_read(texColor, 512, 512, 1, 1, px, 4);
        int ok = (px[2] >= 250 && px[1] <= 5 && px[0] <= 5 && px[3] >= 250);
        printf("PIXEL_CHECK lrz_overdraw_64x BGRA=(%u,%u,%u,%u) pass=%d gmem_passes=%u tiles=%u | draws=%llu words=%llu reg_pkts=%llu kept=%llu static_joined=%llu\n",
               px[0], px[1], px[2], px[3], ok, gmem_passes, gmem_tiles,
               (unsigned long long)ds[0], (unsigned long long)ds[1], (unsigned long long)ds[2],
               (unsigned long long)ds[3], (unsigned long long)ds[11]);
        print_stats("lrz_overdraw_64x_1024", wall, gpu, frames, cpu_sum / frames);
    }

    // 3. Native-Resolution (1600x2560) sRGB UBWC Blended Compositing (16 full-screen layers)
    if (progSrgb && texSrgb && texSrgbRead) {
        api.draw_stats(ds);
        double cpu_sum = 0.0;
        for (int f = -8; f < frames; f++) {
            double f0 = now_ms();
            hakios_metal_cb *cb = api.cb_new(q);
            api.cb_set_profile(cb, 1);
            hakios_metal_render_pass pass{};
            pass.color0 = texSrgb;
            pass.load_action = 2;
            pass.store_action = 1;
            pass.clear_color[0] = 0.1; pass.clear_color[1] = 0.2; pass.clear_color[2] = 0.3; pass.clear_color[3] = 1.0;
            uint64_t zero = 0;
            hakios_metal_buffer *bb = vbBlend;
            for (int i = 0; i < 16; i++) {
                if (i == 1) pass.load_action = 1;
                api.cb_draw(cb, progSrgb, &pass, nullptr, nullptr, 3, 0, 6, 1, &bb, &zero, 1, nullptr, nullptr, 0);
            }
            double f_enc = now_ms() - f0;
            api.cb_commit(cb, nullptr, nullptr);
            api.cb_wait(cb);
            double dt = now_ms() - f0;
            if (api.cb_status(cb) != HAKIOS_METAL_COMPLETED) {
                printf("ERR srgb cb failed: %s\n", api.cb_error(cb));
                return 9;
            }
            double g_ms = (double)api.cb_gpu_nanoseconds(cb) / 1e6;
            api.cb_free(cb);
            if (f >= 0) {
                wall[f] = dt;
                gpu[f] = g_ms;
                cpu_sum += f_enc * 1000.0;
            }
        }
        // Blit 1x1 to linear readback texture to verify UBWC sRGB pixels
        hakios_metal_cb *cbB = api.cb_new(q);
        api.cb_blit(cbB, texSrgb, 0, 800, 1280, 1, 1, texSrgbRead, 0, 0, 0, 1, 1, 0);
        api.cb_commit(cbB, nullptr, nullptr);
        api.cb_wait(cbB);
        api.cb_free(cbB);
        uint8_t spx[4] = {};
        api.texture_read(texSrgbRead, 0, 0, 1, 1, spx, 4);
        printf("PIXEL_CHECK srgb_1600x2560 ubwc=%d BGRA=(%u,%u,%u,%u) nonzero=%d\n",
               srgb_ubwc_ok, spx[0], spx[1], spx[2], spx[3], (spx[0] | spx[1] | spx[2]) != 0);
        print_stats("srgb_16x_1600x2560", wall, gpu, frames, cpu_sum / frames);

        // 3b. Real-hardware UBWC flag-only reset verification (does flag=0x00 return (0,0,0,0) or stale red?)
        if (api.ubwc_reset_probe && texSrgbUbwc) {
            hakios_metal_cb *cbR = api.cb_new(q);
            hakios_metal_render_pass passR{};
            passR.color0 = texSrgbUbwc;
            passR.load_action = 2; passR.store_action = 1;
            passR.clear_color[0] = 1.0; passR.clear_color[1] = 0.0; passR.clear_color[2] = 0.0; passR.clear_color[3] = 1.0;
            uint64_t zero = 0; hakios_metal_buffer *bf = vbFront;
            api.cb_draw(cbR, progSrgb, &passR, nullptr, nullptr, 3, 0, 6, 1, &bf, &zero, 1, nullptr, nullptr, 0);
            api.cb_commit(cbR, nullptr, nullptr);
            api.cb_wait(cbR);
            api.cb_free(cbR);
            // Check red before reset
            hakios_metal_cb *cbB0 = api.cb_new(q);
            api.cb_blit(cbB0, texSrgbUbwc, 0, 800, 1280, 1, 1, texSrgbRead, 0, 0, 0, 1, 1, 0);
            api.cb_commit(cbB0, nullptr, nullptr); api.cb_wait(cbB0); api.cb_free(cbB0);
            uint8_t beforePx[4] = {};
            api.texture_read(texSrgbRead, 0, 0, 1, 1, beforePx, 4);
            // Reset ONLY UBWC flag buffer (as h053privateReset does)
            int prc = api.ubwc_reset_probe(texSrgbUbwc, dev);
            // Read back directly (no draw/clear!)
            hakios_metal_cb *cbB1 = api.cb_new(q);
            api.cb_blit(cbB1, texSrgbUbwc, 0, 800, 1280, 1, 1, texSrgbRead, 0, 0, 0, 1, 1, 0);
            api.cb_commit(cbB1, nullptr, nullptr); api.cb_wait(cbB1); api.cb_free(cbB1);
            uint8_t afterPx[4] = {};
            api.texture_read(texSrgbRead, 0, 0, 1, 1, afterPx, 4);
            int isZero = (afterPx[0] == 0 && afterPx[1] == 0 && afterPx[2] == 0 && afterPx[3] == 0);
            printf("PIXEL_CHECK ubwc_flag_only_reset rc=%d before=(%u,%u,%u,%u) after=(%u,%u,%u,%u) clean_zero=%d\n",
                   prc, beforePx[0], beforePx[1], beforePx[2], beforePx[3],
                   afterPx[0], afterPx[1], afterPx[2], afterPx[3], isZero);
        }

        // 3c. CoreAnimation-shaped 3-draw and 7-draw 1600x2560 UBWC passes
        const int drawCounts[2] = {3, 7};
        for (int dc = 0; dc < 2; dc++) {
            const int nd = drawCounts[dc];
            double cpu_sum2 = 0.0;
            unsigned gp = 0, gt = 0, bp = 0;
            for (int f = -8; f < frames; f++) {
                double f0 = now_ms();
                hakios_metal_cb *cb = api.cb_new(q);
                api.cb_set_profile(cb, 1);
                if (api.cb_set_gmem_binning) api.cb_set_gmem_binning(cb, use_binning);
                hakios_metal_render_pass pass{};
                pass.color0 = texSrgb; pass.load_action = 2; pass.store_action = 1;
                pass.clear_color[0] = 0.1; pass.clear_color[1] = 0.2; pass.clear_color[2] = 0.3; pass.clear_color[3] = 1.0;
                uint64_t zero = 0; hakios_metal_buffer *bb = vbBlend;
                for (int i = 0; i < nd; i++) {
                    if (i == 1) pass.load_action = 1;
                    api.cb_draw(cb, progSrgb, &pass, nullptr, nullptr, 3, 0, 6, 1, &bb, &zero, 1, nullptr, nullptr, 0);
                }
                double f_enc = now_ms() - f0;
                api.cb_commit(cb, nullptr, nullptr); api.cb_wait(cb);
                double dt = now_ms() - f0;
                if (f == 0) {
                    api.cb_gmem_counts(cb, &gp, &gt);
                    if (api.cb_binned_passes) bp = api.cb_binned_passes(cb);
                }
                double g_ms = (double)api.cb_gpu_nanoseconds(cb) / 1e6;
                api.cb_free(cb);
                if (f >= 0) { wall[f] = dt; gpu[f] = g_ms; cpu_sum2 += f_enc * 1000.0; }
            }
            char lbl[48];
            snprintf(lbl, sizeof(lbl), "ca_%ddraws_1600x2560", nd);
            printf("GMEM_INFO %-24s gmem_passes=%u tiles=%u binned=%u\n", lbl, gp, gt, bp);
            print_stats(lbl, wall, gpu, frames, cpu_sum2 / frames);
        }

        // 3d. 64 scattered UI-sized blended quads on 1600x2560 (tests hardware binning!)
        {
            const int nQuads = 64;
            hakios_metal_buffer *vbUi = api.buffer_new(dev, sizeof(Vertex) * 6 * nQuads);
            Vertex *uv = (Vertex *)api.buffer_contents(vbUi);
            for (int i = 0; i < nQuads; i++) {
                int col = i % 8, row = i / 8;
                float cx = -0.875f + col * 0.25f;
                float cy = -0.875f + row * 0.25f;
                fill_rect_quad(uv + i * 6, cx - 0.06f, cy - 0.06f, cx + 0.06f, cy + 0.06f, 0.0f, 0.2f, 0.7f, 0.9f, 0.8f);
            }
            double cpu_sum3 = 0.0;
            unsigned gp = 0, gt = 0, bp = 0;
            for (int f = -8; f < frames; f++) {
                double f0 = now_ms();
                hakios_metal_cb *cb = api.cb_new(q);
                api.cb_set_profile(cb, 1);
                if (api.cb_set_gmem_binning) api.cb_set_gmem_binning(cb, use_binning);
                hakios_metal_render_pass pass{};
                pass.color0 = texSrgb; pass.load_action = 2; pass.store_action = 1;
                pass.clear_color[0] = 0.0; pass.clear_color[1] = 0.0; pass.clear_color[2] = 0.0; pass.clear_color[3] = 1.0;
                for (int i = 0; i < nQuads; i++) {
                    if (i == 1) pass.load_action = 1;
                    uint64_t off = (uint64_t)i * 6 * sizeof(Vertex);
                    hakios_metal_buffer *bu = vbUi;
                    api.cb_draw(cb, progSrgb, &pass, nullptr, nullptr, 3, 0, 6, 1, &bu, &off, 1, nullptr, nullptr, 0);
                }
                double f_enc = now_ms() - f0;
                api.cb_commit(cb, nullptr, nullptr); api.cb_wait(cb);
                double dt = now_ms() - f0;
                if (f == 0) {
                    api.cb_gmem_counts(cb, &gp, &gt);
                    if (api.cb_binned_passes) bp = api.cb_binned_passes(cb);
                }
                double g_ms = (double)api.cb_gpu_nanoseconds(cb) / 1e6;
                api.cb_free(cb);
                if (f >= 0) { wall[f] = dt; gpu[f] = g_ms; cpu_sum3 += f_enc * 1000.0; }
            }
            // Verify 4 corners + center quads aren't dropped by hardware binning
            int hit = 0;
            int coords[4][2] = {{100, 160}, {1500, 160}, {100, 2400}, {1500, 2400}};
            for (int k = 0; k < 4; k++) {
                hakios_metal_cb *cbP = api.cb_new(q);
                api.cb_blit(cbP, texSrgb, 0, coords[k][0], coords[k][1], 1, 1, texSrgbRead, 0, 0, 0, 1, 1, 0);
                api.cb_commit(cbP, nullptr, nullptr); api.cb_wait(cbP); api.cb_free(cbP);
                uint8_t px[4] = {};
                api.texture_read(texSrgbRead, 0, 0, 1, 1, px, 4);
                if (px[0] > 50 || px[1] > 50 || px[2] > 50) hit++;
            }
            printf("GMEM_INFO %-24s gmem_passes=%u tiles=%u binned=%u corner_hits=%d/4\n", "ui_64quads_1600x2560", gp, gt, bp, hit);
            print_stats("ui_64quads_1600x2560", wall, gpu, frames, cpu_sum3 / frames);
            api.buffer_free(vbUi);
        }

        // 3e. CoreAnimation wide-gamut RGBA16Float 7-draw 1600x2560 pass
        hakios_metal_program *prog16f = api.program_new_bitcode(
            tri_pos_vs_bc, sizeof(tri_pos_vs_bc),
            tri_color_fs_bc, sizeof(tri_color_fs_bc),
            115 /* RGBA16Float */);
        hakios_metal_texture *tex16f = api.texture_new(dev, 2, 115, 1600, 2560, 5);
        if (prog16f && tex16f) {
            api.program_set_vertex_attribute(prog16f, 0, 31, 0, 0);
            api.program_set_vertex_attribute(prog16f, 1, 31, 16, 0);
            api.program_set_vertex_layout(prog16f, 0, sizeof(Vertex), 1, 1);
            api.program_set_blend(prog16f, 1, 0, 0, 4, 5, 1, 5, 0xf);
            double cpu_sum4 = 0.0;
            unsigned gp = 0, gt = 0, bp = 0;
            for (int f = -8; f < frames; f++) {
                double f0 = now_ms();
                hakios_metal_cb *cb = api.cb_new(q);
                api.cb_set_profile(cb, 1);
                if (api.cb_set_gmem_binning) api.cb_set_gmem_binning(cb, use_binning);
                hakios_metal_render_pass pass{};
                pass.color0 = tex16f; pass.load_action = 2; pass.store_action = 1;
                pass.clear_color[0] = 0.1; pass.clear_color[1] = 0.2; pass.clear_color[2] = 0.3; pass.clear_color[3] = 1.0;
                uint64_t zero = 0; hakios_metal_buffer *bb = vbBlend;
                for (int i = 0; i < 7; i++) {
                    if (i == 1) pass.load_action = 1;
                    api.cb_draw(cb, prog16f, &pass, nullptr, nullptr, 3, 0, 6, 1, &bb, &zero, 1, nullptr, nullptr, 0);
                }
                double f_enc = now_ms() - f0;
                api.cb_commit(cb, nullptr, nullptr); api.cb_wait(cb);
                double dt = now_ms() - f0;
                if (f == 0) {
                    api.cb_gmem_counts(cb, &gp, &gt);
                    if (api.cb_binned_passes) bp = api.cb_binned_passes(cb);
                }
                double g_ms = (double)api.cb_gpu_nanoseconds(cb) / 1e6;
                api.cb_free(cb);
                if (f >= 0) { wall[f] = dt; gpu[f] = g_ms; cpu_sum4 += f_enc * 1000.0; }
            }
            printf("GMEM_INFO %-24s gmem_passes=%u tiles=%u binned=%u\n", "rgba16f_7draws_1600x2560", gp, gt, bp);
            print_stats("rgba16f_7draws_1600x2560", wall, gpu, frames, cpu_sum4 / frames);
        }
        if (tex16f) api.texture_free(tex16f);
        if (prog16f) api.program_free(prog16f);
    }

    // 4. Multi-Pass / 64 Draws per Frame (4 distinct passes x 16 draws — cross-pass static skip & H022)
    if (texColor && texColor2 && texDepth) {
        api.draw_stats(ds);
        double cpu_sum = 0.0;
        for (int f = -8; f < frames; f++) {
            double f0 = now_ms();
            hakios_metal_cb *cb = api.cb_new(q);
            api.cb_set_profile(cb, 1);
            uint64_t zero = 0;
            for (int p = 0; p < 4; p++) {
                hakios_metal_render_pass pass{};
                pass.color0 = (p & 1) ? texColor2 : texColor;
                pass.load_action = 2;
                pass.store_action = 1;
                pass.depth = texDepth;
                pass.depth_load_action = 2;
                pass.depth_store_action = 0;
                pass.clear_depth = 1.0;
                pass.depth_state_set = 1;
                pass.depth_compare = 1;
                pass.depth_write = 1;
                for (int d = 0; d < 16; d++) {
                    if (d == 1) { pass.load_action = 1; pass.depth_load_action = 1; }
                    hakios_metal_buffer *b = (d == 0) ? vbFront : vbBack;
                    uint64_t off = (d == 0) ? zero : (uint64_t)(d % kOverdraw) * 6 * sizeof(Vertex);
                    api.cb_draw(cb, prog, &pass, nullptr, nullptr, 3, 0, 6, 1, &b, &off, 1, nullptr, nullptr, 0);
                }
            }
            double f_enc = now_ms() - f0;
            api.cb_commit(cb, nullptr, nullptr);
            api.cb_wait(cb);
            double dt = now_ms() - f0;
            double g_ms = (double)api.cb_gpu_nanoseconds(cb) / 1e6;
            api.cb_free(cb);
            if (f >= 0) {
                wall[f] = dt;
                gpu[f] = g_ms;
                cpu_sum += f_enc * 1000.0;
            }
        }
        api.draw_stats(ds);
        printf("DRAW_STATS multipass_4x16 draws=%llu words_in=%llu words_gpu=%llu reg_pkts=%llu kept=%llu static_joined=%llu\n",
               (unsigned long long)ds[0], (unsigned long long)ds[1], (unsigned long long)ds[10],
               (unsigned long long)ds[2], (unsigned long long)ds[3], (unsigned long long)ds[11]);
        print_stats("multipass_4x16_draws", wall, gpu, frames, cpu_sum / frames);
    }

    // 5. Pipelined 120Hz Pacing Stress (180 frames, 3 in-flight)
    if (texColor && texDepth) {
        const int nPacing = 180;
        dispatch_semaphore_t sem = dispatch_semaphore_create(3);
        hakios_metal_cb *ring[3] = {nullptr, nullptr, nullptr};
        double cpu_sum = 0.0;
        double prev = now_ms();
        for (int f = -12; f < nPacing; f++) {
            dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
            int slot = (f + 12) % 3;
            if (ring[slot]) {
                api.cb_wait(ring[slot]);
                if (f >= 3) gpu[f - 3] = (double)api.cb_gpu_nanoseconds(ring[slot]) / 1e6;
                api.cb_free(ring[slot]);
                ring[slot] = nullptr;
            }
            double f0 = now_ms();
            hakios_metal_cb *cb = api.cb_new(q);
            hakios_metal_render_pass pass{};
            pass.color0 = texColor;
            pass.load_action = 2; pass.store_action = 1;
            pass.depth = texDepth;
            pass.depth_load_action = 2; pass.depth_store_action = 0; pass.clear_depth = 1.0;
            pass.depth_state_set = 1; pass.depth_compare = 1; pass.depth_write = 1;
            uint64_t zero = 0;
            hakios_metal_buffer *b0 = vbFront;
            api.cb_draw(cb, prog, &pass, nullptr, nullptr, 3, 0, 6, 1, &b0, &zero, 1, nullptr, nullptr, 0);
            pass.load_action = 1; pass.depth_load_action = 1;
            for (int d = 0; d < 16; d++) {
                uint64_t off = (uint64_t)d * 6 * sizeof(Vertex);
                hakios_metal_buffer *bi = vbBack;
                api.cb_draw(cb, prog, &pass, nullptr, nullptr, 3, 0, 6, 1, &bi, &off, 1, nullptr, nullptr, 0);
            }
            double f_enc = now_ms() - f0;
            ring[slot] = cb;
            api.cb_commit(cb, pacing_cb, (void *)sem);
            double now = now_ms();
            if (f >= 0) {
                wall[f] = now - prev;
                cpu_sum += f_enc * 1000.0;
            }
            prev = now;
        }
        for (int i = 0; i < 3; i++) {
            dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
            if (ring[i]) {
                api.cb_wait(ring[i]);
                int idx = nPacing - 3 + i;
                if (idx >= 0 && idx < nPacing) gpu[idx] = (double)api.cb_gpu_nanoseconds(ring[i]) / 1e6;
                api.cb_free(ring[i]);
                ring[i] = nullptr;
            }
        }
        for (int i = 0; i < 3; i++) dispatch_semaphore_signal(sem);
        dispatch_release(sem);
        print_stats("pipelined_3x_120hz", wall, gpu, nPacing, cpu_sum / nPacing);
    }

    // 6. Transient MTLBuffer allocation churn (128 x 64 KB alloc+zero+free per frame)
    {
        for (int f = -4; f < frames; f++) {
            double f0 = now_ms();
            for (int i = 0; i < 128; i++) {
                hakios_metal_buffer *tb = api.buffer_new(dev, 64 * 1024);
                if (tb) {
                    volatile uint8_t *p = (volatile uint8_t *)api.buffer_contents(tb);
                    if (p) p[0] = (uint8_t)i;
                    api.buffer_free(tb);
                }
            }
            double dt = now_ms() - f0;
            if (f >= 0) { wall[f] = dt; gpu[f] = 0.0; }
        }
        print_stats("buffer_churn_128x64k", wall, gpu, frames, 0.0);
    }

    free(wall);
    free(gpu);
    api.buffer_free(vbBlend);
    api.buffer_free(vbBack);
    api.buffer_free(vbFront);
    if (texDepth) api.texture_free(texDepth);
    if (texColor2) api.texture_free(texColor2);
    if (texColor) api.texture_free(texColor);
    if (texSrgbRead) api.texture_free(texSrgbRead);
    if (texSrgb) api.texture_free(texSrgb);
    if (progSrgb) api.program_free(progSrgb);
    api.program_free(prog);
    api.queue_free(q);
    api.close(dev);
    printf("=== BENCH DONE ===\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 4 && strcmp(argv[1], "--bind-mount") == 0) {
        int use_union = (argc >= 5 && strcmp(argv[4], "union") == 0);
        return run_bind_mount(argv[2], argv[3], use_union);
    }
    if (argc >= 3 && strcmp(argv[1], "--unmount") == 0) {
        return run_unmount(argv[2]);
    }
    if (argc >= 2 && strcmp(argv[1], "--sys-check") == 0) {
        return run_sys_check();
    }
    if (argc >= 3 && strcmp(argv[1], "--bench") == 0) {
        int frames = (argc >= 4) ? atoi(argv[3]) : 60;
        int use_binning = (argc >= 5 && strcmp(argv[4], "--binning") == 0) ? 1 : 0;
        if (frames < 10) frames = 10;
        if (frames > 180) frames = 180;
        return run_bench(argv[2], frames, use_binning);
    }
    printf("Usage:\n"
           "  %s --bench <path/to/libhackios001-metal.dylib> [frames=60]\n"
           "  %s --sys-check\n"
           "  %s --bind-mount <source_dir> <target_dir> [union]\n"
           "  %s --unmount <target_dir>\n",
           argv[0], argv[0], argv[0], argv[0]);
    return 1;
}
