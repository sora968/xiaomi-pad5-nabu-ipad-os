/* SPDX-License-Identifier: MIT */
/* Dynamic Adreno 640 OPP & standby governor policy for Xiaomi Pad 5 (nabu).
 * Designed to eliminate 1% low-frame stalls (instant boost on heavy frames /
 * queue backlog) while cutting idle & screen-off power (stepping down from
 * 675 MHz / 15 GB/s to 257 MHz / 1.8 GB/s when quiet or screen-off). */
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum NabuGpuOppIndex : uint8_t {
    NABU_GPU_OPP_IDLE = 0,   /* 257.0 MHz, ARC 64,  stock DDR 1.80 GB/s */
    NABU_GPU_OPP_MED  = 1,   /* 499.2 MHz, ARC 224, stock DDR 6.22 GB/s */
    NABU_GPU_OPP_HIGH = 2,   /* 585.0 MHz, ARC 256, stock DDR 7.21 GB/s */
    NABU_GPU_OPP_MAX  = 3,   /* 675.0 MHz, ARC 320, stock DDR 8.36 GB/s */
    NABU_GPU_OPP_COUNT = 4
};

struct NabuGpuOppLevel {
    uint32_t gpuKhz;
    uint32_t arcLevel;
    uint32_t ddrKbps;
};

static const NabuGpuOppLevel kNabuGpuOppTable[NABU_GPU_OPP_COUNT] = {
    {257000,  64, 1799000},
    {499200, 224, 6215000},
    {585000, 256, 7211000},
    {675000, 320, 8363000},
};

/* Target 120 Hz frame budget = 8333 us.
 * Keep headroom so 1% low frames do not miss VSync while stepping down cleanly. */
struct NabuGpuPowerConfig {
    uint32_t busyUpMedPct     = 25;    /* rolling GPU busy % -> MED */
    uint32_t busyUpHighPct    = 55;    /* rolling GPU busy % -> HIGH */
    uint32_t busyUpMaxPct     = 78;    /* rolling GPU busy % -> MAX */
    uint32_t busyDownPct      = 15;    /* quiet threshold for stepping down */
    uint32_t frameSpikeHighUs = 5500;  /* single frame > 5.5 ms -> immediate HIGH */
    uint32_t frameSpikeMaxUs  = 7200;  /* single frame > 7.2 ms -> immediate MAX */
    uint32_t backlogBoostJobs = 3;     /* >= 3 in-flight jobs -> immediate boost */
    uint16_t holdMaxSamples   = 20;    /* samples before MAX -> HIGH */
    uint16_t holdHighSamples  = 28;    /* samples before HIGH -> MED */
    uint16_t holdMedSamples   = 40;    /* samples before MED -> IDLE */
};

struct NabuGpuPowerSample {
    uint32_t busyPct;       /* GPU utilization over window [0..100] */
    uint32_t lastFrameUs;   /* Most recent completed frame GPU time (us) */
    uint32_t inFlightJobs;  /* Active uncompleted GPU submissions */
    bool     screenOff;     /* True when display backlight/panel is off */
    uint8_t  thermalLevel;  /* 0=normal, 1=warm (cap HIGH), 2=hot (cap MED) */
};

struct NabuGpuPowerState {
    uint8_t  level = NABU_GPU_OPP_MED;
    uint16_t quiet = 0;
    uint32_t transitions = 0;
    bool     gxKeepAlive = true;
};

static inline uint8_t nabu_gpu_thermal_cap(uint8_t thermalLevel)
{
    if (thermalLevel >= 2) return NABU_GPU_OPP_MED;
    if (thermalLevel == 1) return NABU_GPU_OPP_HIGH;
    return NABU_GPU_OPP_MAX;
}

/* Advances the GPU governor by one sample window. Returns true if the target
 * OPP level or GX keep-alive state changed. */
static inline bool nabu_gpu_power_step(NabuGpuPowerState *st,
                                       const NabuGpuPowerSample &s,
                                       const NabuGpuPowerConfig &cfg = {})
{
    const uint8_t prevLevel = st->level;
    const bool prevKeepAlive = st->gxKeepAlive;

    if (s.screenOff && s.inFlightJobs == 0) {
        st->level = NABU_GPU_OPP_IDLE;
        st->quiet = 0;
        st->gxKeepAlive = false;
        if (st->level != prevLevel || st->gxKeepAlive != prevKeepAlive) {
            st->transitions++;
            return true;
        }
        return false;
    }

    st->gxKeepAlive = true;

    uint8_t desired = NABU_GPU_OPP_IDLE;
    if (s.busyPct >= cfg.busyUpMaxPct || s.lastFrameUs >= cfg.frameSpikeMaxUs ||
        s.inFlightJobs >= cfg.backlogBoostJobs + 2) {
        desired = NABU_GPU_OPP_MAX;
    } else if (s.busyPct >= cfg.busyUpHighPct || s.lastFrameUs >= cfg.frameSpikeHighUs ||
               s.inFlightJobs >= cfg.backlogBoostJobs) {
        desired = NABU_GPU_OPP_HIGH;
    } else if (s.busyPct >= cfg.busyUpMedPct || s.inFlightJobs > 0) {
        desired = NABU_GPU_OPP_MED;
    }

    const uint8_t cap = nabu_gpu_thermal_cap(s.thermalLevel);
    if (desired > cap) desired = cap;

    if (desired > st->level) {
        /* Up immediately to protect 1% low frame times. */
        st->level = desired;
        st->quiet = 0;
    } else if (st->level > cap) {
        st->level = cap;
        st->quiet = 0;
    } else if (desired < st->level) {
        const bool calm = (s.busyPct < cfg.busyDownPct) || (desired < st->level && st->level >= NABU_GPU_OPP_HIGH);
        if (calm) {
            const uint16_t hold = (st->level == NABU_GPU_OPP_MAX)  ? cfg.holdMaxSamples :
                                  (st->level == NABU_GPU_OPP_HIGH) ? cfg.holdHighSamples :
                                                                     cfg.holdMedSamples;
            if (++st->quiet >= hold) {
                st->level = uint8_t(st->level - 1);
                st->quiet = 0;
            }
        } else {
            st->quiet = 0;
        }
    } else {
        st->quiet = 0;
    }

    if (st->level != prevLevel || st->gxKeepAlive != prevKeepAlive) {
        st->transitions++;
        return true;
    }
    return false;
}
