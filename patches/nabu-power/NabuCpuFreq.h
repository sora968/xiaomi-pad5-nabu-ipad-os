// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef NABU_CPUFREQ_H
#define NABU_CPUFREQ_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Captured nabu DT qcom,clk-cpu-osm: osm_l3_base, osm_pwrcl_base (cpu0-3),
 * osm_perfcl_base (cpu4-6) and osm_perfpcl_base (cpu7), 0x1400 bytes each.
 * Register layout: Linux qcom-cpufreq-hw.c (OSM) and interconnect osm-l3.c.
 * The OSM switches clock source and rail voltage itself for a requested row.
 * One 16 KiB-aligned mapping covers the four blocks.
 */
enum { NABU_OSM_L3, NABU_OSM_SMALL, NABU_OSM_BIG, NABU_OSM_PRIME, NABU_OSM_DOMAINS };
#define NABU_OSM_MAP_PA 0x18320000ULL
#define NABU_OSM_MAP_BYTES 0xc000
static const uint64_t nabu_osm_pa[NABU_OSM_DOMAINS] = {
    0x18321000ULL, 0x18323000ULL, 0x18325800ULL, 0x18327800ULL
};
/* Per-core request registers of a domain whose DCVS_CTRL bit 0 is set. */
static const uint8_t nabu_osm_cores[NABU_OSM_DOMAINS] = { 1, 4, 3, 1 };
/* This unit under Android: L3 devfreq max_freq and each policy's
 * cpuinfo_max_freq, kHz. No row above them is requested. */
static const uint32_t nabu_osm_stock_max_khz[NABU_OSM_DOMAINS] = {
    1612800, 1785600, 2419200, 2956800
};
#define NABU_OSM_DCVS_CTRL 0x0bc
#define NABU_OSM_FREQ_LUT 0x110
#define NABU_OSM_LUT_STRIDE 32
#define NABU_OSM_LUT_ROWS 40
#define NABU_OSM_CURRENT_VOTE 0x704
#define NABU_OSM_PERF_STATE 0x920

/* tsens@c222000 readings at 0x0c263000: sensors 1-4 cpu0-3, 5-6 CPU subsystem,
 * 7-14 cpu4-7. Linux tsens-v2.c Sn_STATUS: bit 21 valid, low 12 bits signed
 * tenths of a degree. Read only. */
#define NABU_TSENS_MAP_PA 0x0c260000ULL
#define NABU_TSENS_MAP_BYTES 0x4000
#define NABU_TSENS0_PA 0x0c263000ULL
#define NABU_TSENS_STATUS(sensor) (0xa0 + 4 * (sensor))
#define NABU_TSENS_CPU_FIRST 1
#define NABU_TSENS_CPU_COUNT 14

/* MCCC, the DDR memory controller's clock controller: Android's debugcc
 * (syscon@90b0000 in this unit's Android device tree) reads the controller
 * clock's period, in picoseconds, at +0x50 and reports 10^12 / period Hz as
 * measure_only_mccc_clk. Read only; a zero period reads as no frequency. */
#define NABU_MCCC_MAP_PA 0x090b0000ULL
#define NABU_MCCC_MAP_BYTES 0x1000
#define NABU_MCCC_PERIOD 0x50

static inline uint32_t nabu_mccc_khz(uint32_t period_ps)
{
    return period_ps ? (uint32_t)(1000000000ULL / period_ps) : 0;
}

/* Every sample's DDR clock over one report window: the lowest, highest and
 * last reading, kHz, and the raw period last read. */
struct NabuDdrWindow {
    uint32_t low, high, last, raw;
};

static inline void nabu_ddr_sample(struct NabuDdrWindow *window, uint32_t period_ps)
{
    const uint32_t khz = nabu_mccc_khz(period_ps);
    window->raw = period_ps;
    window->last = khz;
    if (!window->high || khz > window->high) window->high = khz;
    if (!window->low || khz < window->low) window->low = khz;
}

#define NABU_CPUFREQ_SAMPLE_MS 8
#define NABU_CPUFREQ_IDLE_SAMPLE_MS 24
#define NABU_CPUFREQ_SCREEN_OFF_SAMPLE_MS 100
#define NABU_CPUFREQ_LOAD_SAMPLES 8     /* 64 ms per-core rolling workload */
#define NABU_CPUFREQ_MID_UP_PERCENT 20
#define NABU_CPUFREQ_HIGH_UP_PERCENT 55
#define NABU_CPUFREQ_BURST_MID_PERCENT 55
#define NABU_CPUFREQ_BURST_HIGH_PERCENT 80
#define NABU_CPUFREQ_UP_PERCENT 25      /* kept for legacy callers */
#define NABU_CPUFREQ_DOWN_PERCENT 15
#define NABU_CPUFREQ_HIGH_HOLD_SAMPLES 24 /* 192 ms before stepping HIGH -> MID */
#define NABU_CPUFREQ_MID_HOLD_SAMPLES 40  /* 320 ms buffer at MID before MID -> LOW */
#define NABU_CPUFREQ_HOLD_SAMPLES 32      /* legacy quiet window */
#define NABU_CPUFREQ_IDLE_BACKOFF_SAMPLES 64
#define NABU_THERMAL_EVERY_SAMPLES 25   /* 200 ms */
#define NABU_CPUFREQ_REPORT_SAMPLES 625 /* 5 s */

enum { NABU_PERF_LOW = 0, NABU_PERF_MID = 1, NABU_PERF_HIGH = 2 };

struct NabuOsmTable {
    uint32_t khz[NABU_OSM_LUT_ROWS];
    uint8_t cores[NABU_OSM_LUT_ROWS];
    uint8_t rows, low, warm, high;
};

/* A row is [31:30] source (0: the fixed 300 MHz source), [18:16] core count,
 * [7:0] multiple of 19.2 MHz; the table ends by repeating its last frequency.
 * Rows with fewer than the table's most cores are boost rows and are not used.
 * low/high are the slowest and fastest usable rows up to the stock maximum,
 * warm the fastest usable row up to two thirds of it. */
static inline void nabu_osm_decode(const uint32_t *words, uint32_t stock_max_khz,
                                   struct NabuOsmTable *table)
{
    uint8_t most = 0;
    table->rows = 0;
    for (unsigned i = 0; i < NABU_OSM_LUT_ROWS; i++) {
        uint32_t khz = (words[i] >> 30) ? 19200 * (words[i] & 0xff) : 300000;
        uint8_t cores = (words[i] >> 16) & 7;
        if (i && khz == table->khz[i - 1]) break;
        table->khz[i] = khz;
        table->cores[i] = cores;
        table->rows = (uint8_t)(i + 1);
        if (cores > most) most = cores;
    }
    uint32_t low = UINT32_MAX, warm = 0, high = 0;
    for (unsigned i = 0; i < table->rows; i++) {
        uint32_t khz = table->khz[i];
        if (table->cores[i] != most || khz > stock_max_khz) continue;
        if (khz < low) { low = khz; table->low = (uint8_t)i; }
        if (khz >= high) { high = khz; table->high = (uint8_t)i; }
        if (khz <= stock_max_khz / 3 * 2 && khz >= warm) { warm = khz; table->warm = (uint8_t)i; }
    }
}

static inline void nabu_osm_request(volatile uint32_t *regs, unsigned cores, uint32_t row)
{
    unsigned requests = (regs[NABU_OSM_DCVS_CTRL / 4] & 1) ? cores : 1;
    for (unsigned i = 0; i < requests; i++) regs[NABU_OSM_PERF_STATE / 4 + i] = row;
}

static inline unsigned nabu_cpu_domain(uint32_t phys_id)
{
    uint32_t core = (phys_id >> 8) & 0xff;
    return core < 4 ? NABU_OSM_SMALL : core < 7 ? NABU_OSM_BIG : NABU_OSM_PRIME;
}

static inline uint32_t nabu_cpu_busy_percent(uint64_t elapsed, uint64_t idle)
{
    return idle < elapsed ? (uint32_t)((elapsed - idle) * 100 / elapsed) : 0;
}

/* Smooth each core before taking a domain maximum. Taking the maximum of
 * every 4 ms sample first treated work migrating between cores as continuous
 * demand, and a short wakeup repeatedly restarted the old 1 s downshift hold.
 * Keep elapsed and busy time, rather than averaging rounded percentages, so
 * scheduler-delayed samples carry their actual duration. */
struct NabuCpuLoadWindow {
    uint64_t elapsed[NABU_CPUFREQ_LOAD_SAMPLES];
    uint64_t busy[NABU_CPUFREQ_LOAD_SAMPLES][8];
    uint64_t total_elapsed, total_busy[8];
    unsigned next;
};

static inline void nabu_cpu_load_sample(struct NabuCpuLoadWindow *window,
                                       uint64_t elapsed, const uint64_t *idle,
                                       unsigned cpus, uint32_t *load)
{
    const unsigned slot = window->next;
    window->total_elapsed -= window->elapsed[slot];
    window->total_elapsed += elapsed;
    window->elapsed[slot] = elapsed;
    for (unsigned i = 0; i < cpus; i++) {
        const uint64_t busy = idle[i] < elapsed ? elapsed - idle[i] : 0;
        window->total_busy[i] -= window->busy[slot][i];
        window->total_busy[i] += busy;
        window->busy[slot][i] = busy;
        load[i] = window->total_elapsed ?
            (uint32_t)(window->total_busy[i] * 100 / window->total_elapsed) : 0;
    }
    window->next = (slot + 1) % NABU_CPUFREQ_LOAD_SAMPLES;
}

/* A saturated thread can migrate across the three big cores and prime.
 * Their combined load must still request performance even if each individual
 * rolling average is small. Half the total gives a full migrating thread
 * 50% pressure, while the measured desktop's quarter-core stays below DOWN. */
static inline uint32_t nabu_cpu_pressure(uint32_t peak, uint32_t total)
{
    uint32_t shared = total / 2;
    if (shared > 100) shared = 100;
    return peak > shared ? peak : shared;
}

/* One sample of the smoothed domain pressure + instant single-sample burst.
 * Scales across LOW / MID(warm) / HIGH to prevent 1% low-frame drops on sudden
 * UI/scroll onset while avoiding max-voltage spikes during light 120 Hz loads. */
struct NabuCpuDemand {
    bool high;      /* true whenever level > NABU_PERF_LOW */
    uint8_t level;  /* NABU_PERF_LOW, NABU_PERF_MID, or NABU_PERF_HIGH */
    uint16_t quiet;
};

static inline void nabu_cpu_demand_step(struct NabuCpuDemand *demand,
                                        uint32_t rolling_percent,
                                        uint32_t instant_percent)
{
    if (demand->high && demand->level == NABU_PERF_LOW)
        demand->level = NABU_PERF_HIGH;

    if (rolling_percent >= NABU_CPUFREQ_HIGH_UP_PERCENT ||
        instant_percent >= NABU_CPUFREQ_BURST_HIGH_PERCENT) {
        demand->level = NABU_PERF_HIGH;
        demand->quiet = 0;
    } else if (rolling_percent >= NABU_CPUFREQ_MID_UP_PERCENT ||
               instant_percent >= NABU_CPUFREQ_BURST_MID_PERCENT) {
        if (demand->level < NABU_PERF_MID) {
            demand->level = NABU_PERF_MID;
            demand->quiet = 0;
        } else if (demand->level == NABU_PERF_HIGH) {
            if (++demand->quiet >= NABU_CPUFREQ_HIGH_HOLD_SAMPLES) {
                demand->level = NABU_PERF_MID;
                demand->quiet = 0;
            }
        } else {
            demand->quiet = 0;
        }
    } else if (rolling_percent >= NABU_CPUFREQ_DOWN_PERCENT) {
        if (demand->level == NABU_PERF_HIGH) {
            if (++demand->quiet >= NABU_CPUFREQ_HIGH_HOLD_SAMPLES) {
                demand->level = NABU_PERF_MID;
                demand->quiet = 0;
            }
        } else if (demand->level == NABU_PERF_MID) {
            demand->quiet = 0;
        }
    } else {
        if (demand->level == NABU_PERF_HIGH) {
            if (++demand->quiet >= NABU_CPUFREQ_HIGH_HOLD_SAMPLES) {
                demand->level = NABU_PERF_MID;
                demand->quiet = 0;
            }
        } else if (demand->level == NABU_PERF_MID) {
            if (++demand->quiet >= NABU_CPUFREQ_MID_HOLD_SAMPLES) {
                demand->level = NABU_PERF_LOW;
                demand->quiet = 0;
            }
        }
    }
    demand->high = demand->level != NABU_PERF_LOW;
}

static inline void nabu_cpu_demand(struct NabuCpuDemand *demand, uint32_t busiest_percent)
{
    nabu_cpu_demand_step(demand, busiest_percent, 0);
}

/* The hottest of the sensors that hold a reading; a sensor between two
 * conversions has its valid bit clear for a moment. */
static inline int32_t nabu_tsens_hottest(const uint32_t *status, unsigned count)
{
    int32_t hottest = -2730;
    for (unsigned i = 0; i < count; i++) {
        int32_t tenths = (int32_t)(status[i] << 20) >> 20;
        if ((status[i] & (1u << 21)) && tenths > hottest) hottest = tenths;
    }
    return hottest;
}

/* Android's passive trips on these sensors are 110 and 125 degrees. Cap at the
 * warm row from 95, the low row from 105; release 10 degrees lower. */
enum { NABU_THERMAL_NORMAL, NABU_THERMAL_WARM, NABU_THERMAL_HOT };

static inline unsigned nabu_thermal_level(unsigned level, int32_t tenths)
{
    if (tenths >= 1050) return NABU_THERMAL_HOT;
    if (level == NABU_THERMAL_HOT) return tenths >= 950 ? NABU_THERMAL_HOT : NABU_THERMAL_WARM;
    if (tenths >= 950) return NABU_THERMAL_WARM;
    return level == NABU_THERMAL_WARM && tenths >= 850 ? NABU_THERMAL_WARM : NABU_THERMAL_NORMAL;
}

static inline uint32_t nabu_osm_row_for_level(const struct NabuOsmTable *table,
                                              unsigned level, unsigned thermal)
{
    if (level == NABU_PERF_LOW || thermal == NABU_THERMAL_HOT) return table->low;
    if (level == NABU_PERF_MID || thermal == NABU_THERMAL_WARM) return table->warm;
    return table->high;
}

static inline uint32_t nabu_osm_row(const struct NabuOsmTable *table, bool high, unsigned thermal)
{
    return nabu_osm_row_for_level(table, high ? NABU_PERF_HIGH : NABU_PERF_LOW, thermal);
}

/* The small cores follow their own busiest core. The scheduler moves a thread
 * between the big cores and the prime core, so those two domains share one
 * demand. L3 tracks the higher of small/fast demand. pinned (nabu-cpufreq=2)
 * keeps every domain at HIGH; screen_off caps big/prime/L3 to LOW and relaxes
 * polling to 100 ms to cut standby drain. */
struct NabuCpuFreq {
    struct NabuOsmTable table[NABU_OSM_DOMAINS];
    struct NabuCpuDemand small, fast;
    unsigned thermal;
    uint32_t row[NABU_OSM_DOMAINS];
    bool pinned;
    bool screen_off;
    uint16_t idle_samples;
};

static inline uint32_t nabu_cpufreq_sample_ms(const struct NabuCpuFreq *freq)
{
    if (freq->screen_off) return NABU_CPUFREQ_SCREEN_OFF_SAMPLE_MS;
    if (!freq->pinned && freq->idle_samples >= NABU_CPUFREQ_IDLE_BACKOFF_SAMPLES)
        return NABU_CPUFREQ_IDLE_SAMPLE_MS;
    return NABU_CPUFREQ_SAMPLE_MS;
}

/* busiest[d]: smoothed rolling pressure of domain d; instant[d]: single-sample
 * peak load of domain d (optional, may be NULL). Returns bit d for each domain
 * whose row[d] is now a different request. */
static inline unsigned nabu_cpufreq_step_ex(struct NabuCpuFreq *freq,
                                            const uint32_t *busiest,
                                            const uint32_t *instant)
{
    uint32_t fast_roll = busiest[NABU_OSM_BIG] > busiest[NABU_OSM_PRIME] ?
        busiest[NABU_OSM_BIG] : busiest[NABU_OSM_PRIME];
    uint32_t small_inst = instant ? instant[NABU_OSM_SMALL] : 0;
    uint32_t fast_inst = 0;
    if (instant) {
        fast_inst = instant[NABU_OSM_BIG] > instant[NABU_OSM_PRIME] ?
            instant[NABU_OSM_BIG] : instant[NABU_OSM_PRIME];
    }

    unsigned target[NABU_OSM_DOMAINS];
    if (freq->screen_off) {
        /* Standby: pin big/prime/L3 to LOW; allow small cores up to MID only
         * if sustained background work saturates them. */
        freq->fast.level = NABU_PERF_LOW;
        freq->fast.high = false;
        freq->fast.quiet = 0;
        nabu_cpu_demand_step(&freq->small, busiest[NABU_OSM_SMALL], 0);
        if (freq->small.level > NABU_PERF_MID) freq->small.level = NABU_PERF_MID;
        freq->small.high = freq->small.level != NABU_PERF_LOW;
        target[NABU_OSM_SMALL] = freq->small.level;
        target[NABU_OSM_BIG] = NABU_PERF_LOW;
        target[NABU_OSM_PRIME] = NABU_PERF_LOW;
        target[NABU_OSM_L3] = NABU_PERF_LOW;
        freq->idle_samples = NABU_CPUFREQ_IDLE_BACKOFF_SAMPLES;
    } else {
        nabu_cpu_demand_step(&freq->small, busiest[NABU_OSM_SMALL], small_inst);
        nabu_cpu_demand_step(&freq->fast, fast_roll, fast_inst);
        target[NABU_OSM_SMALL] = freq->pinned ? NABU_PERF_HIGH : freq->small.level;
        target[NABU_OSM_BIG] = target[NABU_OSM_PRIME] =
            freq->pinned ? NABU_PERF_HIGH : freq->fast.level;
        target[NABU_OSM_L3] = target[NABU_OSM_SMALL] > target[NABU_OSM_BIG] ?
            target[NABU_OSM_SMALL] : target[NABU_OSM_BIG];
        if (!freq->pinned && target[NABU_OSM_L3] == NABU_PERF_LOW) {
            if (freq->idle_samples < NABU_CPUFREQ_IDLE_BACKOFF_SAMPLES)
                freq->idle_samples++;
        } else {
            freq->idle_samples = 0;
        }
    }

    unsigned changed = 0;
    for (unsigned d = 0; d < NABU_OSM_DOMAINS; d++) {
        uint32_t row = nabu_osm_row_for_level(&freq->table[d], target[d], freq->thermal);
        if (row != freq->row[d]) {
            freq->row[d] = row;
            changed |= 1u << d;
        }
    }
    return changed;
}

static inline unsigned nabu_cpufreq_step(struct NabuCpuFreq *freq, const uint32_t *busiest)
{
    return nabu_cpufreq_step_ex(freq, busiest, NULL);
}
#endif
