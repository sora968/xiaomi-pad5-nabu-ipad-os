// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "NabuCpuFreq.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// This unit's Android tables: L3 devfreq available_frequencies and each
// policy's scaling_available_frequencies, kHz.
static const uint32_t l3_khz[] = {300000, 403200, 499200, 614400, 710400, 806400, 902400, 998400,
    1075200, 1171200, 1267200, 1344000, 1440000, 1536000, 1612800};
static const uint32_t small_khz[] = {300000, 403200, 499200, 576000, 672000, 768000, 844800, 940800,
    1036800, 1113600, 1209600, 1305600, 1382400, 1478400, 1555200, 1632000, 1708800, 1785600};
static const uint32_t big_khz[] = {710400, 825600, 940800, 1056000, 1171200, 1286400, 1401600,
    1497600, 1612800, 1708800, 1804800, 1920000, 2016000, 2131200, 2227200, 2323200, 2419200};
static const uint32_t prime_khz[] = {825600, 940800, 1056000, 1171200, 1286400, 1401600, 1497600,
    1612800, 1708800, 1804800, 1920000, 2016000, 2131200, 2227200, 2323200, 2419200, 2534400,
    2649600, 2745600, 2841600, 2956800};

static uint32_t word(uint32_t khz, unsigned cores)
{
    return khz == 300000 ? cores << 16 : 1u << 30 | cores << 16 | khz / 19200;
}

template <unsigned N>
static unsigned fill(uint32_t *words, const uint32_t (&khz)[N], unsigned cores)
{
    for (unsigned i = 0; i < NABU_OSM_LUT_ROWS; i++) words[i] = word(khz[i < N ? i : N - 1], cores);
    return N;
}

static void decode()
{
    uint32_t words[NABU_OSM_LUT_ROWS];
    struct NabuOsmTable t = {};
    unsigned rows = fill(words, small_khz, 4);
    nabu_osm_decode(words, 1785600, &t);
    assert(t.rows == rows && t.low == 0 && t.high == 17 && t.warm == 9);
    assert(t.khz[0] == 300000 && t.khz[9] == 1113600 && t.khz[17] == 1785600);

    rows = fill(words, big_khz, 4);
    nabu_osm_decode(words, 2419200, &t);
    assert(t.rows == rows && t.low == 0 && t.high == 16 && t.khz[t.warm] == 1612800);

    rows = fill(words, prime_khz, 4);
    nabu_osm_decode(words, 2956800, &t);
    assert(t.rows == rows && t.khz[t.low] == 825600 && t.high == 20 && t.khz[t.warm] == 1920000);

    rows = fill(words, l3_khz, 1);
    nabu_osm_decode(words, 1612800, &t);
    assert(t.rows == rows && t.low == 0 && t.high == 14 && t.khz[t.warm] == 1075200);

    // A single-core boost row above the full-core rows is never requested.
    fill(words, big_khz, 4);
    words[17] = word(2419200 + 19200 * 5, 1);
    for (unsigned i = 18; i < NABU_OSM_LUT_ROWS; i++) words[i] = words[17];
    nabu_osm_decode(words, 2956800, &t);
    assert(t.rows == 18 && t.high == 16);

    // A full-core row above this unit's Android maximum is not requested either.
    fill(words, prime_khz, 4);
    nabu_osm_decode(words, 2841600, &t);
    assert(t.rows == 21 && t.khz[t.high] == 2841600);

    // A slower row after a faster one still ends up as the low row.
    fill(words, big_khz, 4);
    words[0] = word(big_khz[1], 4);
    words[1] = word(big_khz[0], 4);
    nabu_osm_decode(words, 2419200, &t);
    assert(t.low == 1 && t.high == 16);
}

static void request()
{
    static uint32_t regs[0x1400 / 4];
    regs[NABU_OSM_DCVS_CTRL / 4] = 1;
    nabu_osm_request(regs, 3, 16);
    assert(regs[0x920 / 4] == 16 && regs[0x924 / 4] == 16 && regs[0x928 / 4] == 16 && regs[0x92c / 4] == 0);
    memset(regs, 0, sizeof(regs));
    nabu_osm_request(regs, 4, 9);
    assert(regs[0x920 / 4] == 9 && regs[0x924 / 4] == 0);
    assert(nabu_cpu_domain(0x000) == NABU_OSM_SMALL && nabu_cpu_domain(0x300) == NABU_OSM_SMALL);
    assert(nabu_cpu_domain(0x400) == NABU_OSM_BIG && nabu_cpu_domain(0x600) == NABU_OSM_BIG);
    assert(nabu_cpu_domain(0x700) == NABU_OSM_PRIME);
    assert(nabu_cpu_busy_percent(100, 25) == 75 && nabu_cpu_busy_percent(100, 0) == 100);
    assert(nabu_cpu_busy_percent(100, 100) == 0 && nabu_cpu_busy_percent(100, 130) == 0);
}

static void demand()
{
    struct NabuCpuDemand d = {};
    nabu_cpu_demand(&d, 19);
    assert(!d.high && d.level == NABU_PERF_LOW);

    // Light/medium UI load enters MID (warm) rather than max-voltage HIGH.
    nabu_cpu_demand(&d, 25);
    assert(d.high && d.level == NABU_PERF_MID);
    for (unsigned i = 0; i < NABU_CPUFREQ_MID_HOLD_SAMPLES - 1; i++) nabu_cpu_demand(&d, 9);
    assert(d.high && d.level == NABU_PERF_MID);
    nabu_cpu_demand(&d, NABU_CPUFREQ_DOWN_PERCENT); // Neither up nor quiet.
    for (unsigned i = 0; i < NABU_CPUFREQ_MID_HOLD_SAMPLES - 1; i++) nabu_cpu_demand(&d, 0);
    assert(d.high && d.level == NABU_PERF_MID);
    nabu_cpu_demand(&d, 0);
    assert(!d.high && d.level == NABU_PERF_LOW && !d.quiet);

    // Heavy load escalates to HIGH, then steps down gracefully HIGH -> MID -> LOW.
    nabu_cpu_demand(&d, 80);
    assert(d.high && d.level == NABU_PERF_HIGH);
    for (unsigned i = 0; i < NABU_CPUFREQ_HIGH_HOLD_SAMPLES - 1; i++) nabu_cpu_demand(&d, 30);
    assert(d.level == NABU_PERF_HIGH);
    nabu_cpu_demand(&d, 30);
    assert(d.level == NABU_PERF_MID && !d.quiet);

    // Instant single-sample burst raises immediately from LOW (prevents 1% low-frame drops).
    d = {};
    nabu_cpu_demand_step(&d, 8, NABU_CPUFREQ_BURST_MID_PERCENT);
    assert(d.level == NABU_PERF_MID);
    nabu_cpu_demand_step(&d, 12, NABU_CPUFREQ_BURST_HIGH_PERCENT);
    assert(d.level == NABU_PERF_HIGH);
}

static void thermal()
{
    const uint32_t valid = 1u << 21;
    uint32_t status[4] = {valid | 251, 0xfff, valid | 903, valid | (uint32_t(-55) & 0xfff)};
    assert(nabu_tsens_hottest(status, 4) == 903);
    assert(nabu_tsens_hottest(status + 3, 1) == -55);
    assert(nabu_tsens_hottest(status + 1, 1) == -2730);

    assert(nabu_thermal_level(NABU_THERMAL_NORMAL, 949) == NABU_THERMAL_NORMAL);
    assert(nabu_thermal_level(NABU_THERMAL_NORMAL, 950) == NABU_THERMAL_WARM);
    assert(nabu_thermal_level(NABU_THERMAL_WARM, 850) == NABU_THERMAL_WARM);
    assert(nabu_thermal_level(NABU_THERMAL_WARM, 849) == NABU_THERMAL_NORMAL);
    assert(nabu_thermal_level(NABU_THERMAL_WARM, 1050) == NABU_THERMAL_HOT);
    assert(nabu_thermal_level(NABU_THERMAL_NORMAL, 1100) == NABU_THERMAL_HOT);
    assert(nabu_thermal_level(NABU_THERMAL_HOT, 950) == NABU_THERMAL_HOT);
    assert(nabu_thermal_level(NABU_THERMAL_HOT, 949) == NABU_THERMAL_WARM);
    assert(nabu_thermal_level(NABU_THERMAL_NORMAL, -2730) == NABU_THERMAL_NORMAL);
}

static void step()
{
    struct NabuCpuFreq f = {};
    uint32_t words[NABU_OSM_LUT_ROWS];
    fill(words, l3_khz, 1);
    nabu_osm_decode(words, nabu_osm_stock_max_khz[NABU_OSM_L3], &f.table[NABU_OSM_L3]);
    fill(words, small_khz, 4);
    nabu_osm_decode(words, nabu_osm_stock_max_khz[NABU_OSM_SMALL], &f.table[NABU_OSM_SMALL]);
    fill(words, big_khz, 4);
    nabu_osm_decode(words, nabu_osm_stock_max_khz[NABU_OSM_BIG], &f.table[NABU_OSM_BIG]);
    fill(words, prime_khz, 4);
    nabu_osm_decode(words, nabu_osm_stock_max_khz[NABU_OSM_PRIME], &f.table[NABU_OSM_PRIME]);
    auto khz = [&](unsigned d) { return f.table[d].khz[f.row[d]]; };
    const unsigned all = 15, fast = 1u << NABU_OSM_L3 | 1u << NABU_OSM_BIG | 1u << NABU_OSM_PRIME;
    uint32_t idle[NABU_OSM_DOMAINS] = {};

    // Firmware rows (big and prime at their lowest) to the startup high rows.
    f.row[NABU_OSM_L3] = 8;
    f.row[NABU_OSM_SMALL] = 12;
    f.small.high = f.fast.high = true;
    f.small.level = f.fast.level = NABU_PERF_HIGH;
    assert(nabu_cpufreq_step(&f, idle) == all);
    assert(khz(NABU_OSM_L3) == 1612800 && khz(NABU_OSM_SMALL) == 1785600);
    assert(khz(NABU_OSM_BIG) == 2419200 && khz(NABU_OSM_PRIME) == 2956800);
    // Graceful step-down: HIGH -> MID after HIGH_HOLD, then MID -> LOW after MID_HOLD.
    for (unsigned i = 0; i < NABU_CPUFREQ_HIGH_HOLD_SAMPLES - 2; i++) assert(!nabu_cpufreq_step(&f, idle));
    assert(nabu_cpufreq_step(&f, idle) == all);
    assert(khz(NABU_OSM_L3) == 1075200 && khz(NABU_OSM_SMALL) == 1113600);
    assert(khz(NABU_OSM_BIG) == 1612800 && khz(NABU_OSM_PRIME) == 1920000);
    for (unsigned i = 0; i < NABU_CPUFREQ_MID_HOLD_SAMPLES - 1; i++) assert(!nabu_cpufreq_step(&f, idle));
    assert(nabu_cpufreq_step(&f, idle) == all);
    assert(khz(NABU_OSM_L3) == 300000 && khz(NABU_OSM_SMALL) == 300000);
    assert(khz(NABU_OSM_BIG) == 710400 && khz(NABU_OSM_PRIME) == 825600);

    // Sustained screen-on idle relaxes polling interval 8 ms -> 24 ms.
    assert(nabu_cpufreq_sample_ms(&f) == NABU_CPUFREQ_SAMPLE_MS);
    for (unsigned i = 0; i < NABU_CPUFREQ_IDLE_BACKOFF_SAMPLES; i++) nabu_cpufreq_step(&f, idle);
    assert(nabu_cpufreq_sample_ms(&f) == NABU_CPUFREQ_IDLE_SAMPLE_MS);

    // Medium big-core UI load uses MID (warm) for efficiency and snaps polling back to 8 ms.
    uint32_t mid_big[NABU_OSM_DOMAINS] = {};
    mid_big[NABU_OSM_BIG] = 35;
    assert(nabu_cpufreq_step(&f, mid_big) == fast);
    assert(khz(NABU_OSM_BIG) == 1612800 && khz(NABU_OSM_PRIME) == 1920000 && khz(NABU_OSM_L3) == 1075200);
    assert(khz(NABU_OSM_SMALL) == 300000);
    assert(nabu_cpufreq_sample_ms(&f) == NABU_CPUFREQ_SAMPLE_MS);

    // Heavy big-core load raises big, prime and L3 to HIGH.
    uint32_t big[NABU_OSM_DOMAINS] = {};
    big[NABU_OSM_BIG] = 60;
    assert(nabu_cpufreq_step(&f, big) == fast);
    assert(khz(NABU_OSM_BIG) == 2419200 && khz(NABU_OSM_PRIME) == 2956800 && khz(NABU_OSM_L3) == 1612800);
    assert(khz(NABU_OSM_SMALL) == 300000);
    uint32_t prime[NABU_OSM_DOMAINS] = {};
    prime[NABU_OSM_PRIME] = 100;
    assert(!nabu_cpufreq_step(&f, prime));

    f.thermal = NABU_THERMAL_WARM;
    assert(nabu_cpufreq_step(&f, big) == fast);
    assert(khz(NABU_OSM_BIG) == 1612800 && khz(NABU_OSM_PRIME) == 1920000 && khz(NABU_OSM_L3) == 1075200);
    f.thermal = NABU_THERMAL_HOT;
    assert(nabu_cpufreq_step(&f, big) == fast);
    assert(khz(NABU_OSM_BIG) == 710400 && khz(NABU_OSM_PRIME) == 825600 && khz(NABU_OSM_L3) == 300000);
    f.thermal = NABU_THERMAL_NORMAL;
    assert(nabu_cpufreq_step(&f, big) == fast);

    // Screen-off standby forces big/prime/L3 to LOW and relaxes polling to 100 ms.
    f.screen_off = true;
    uint32_t bg[NABU_OSM_DOMAINS] = {0, 80, 90, 90};
    nabu_cpufreq_step_ex(&f, bg, bg);
    assert(khz(NABU_OSM_BIG) == 710400 && khz(NABU_OSM_PRIME) == 825600 && khz(NABU_OSM_L3) == 300000);
    assert(khz(NABU_OSM_SMALL) == 1113600); // Small capped at MID even under heavy background work.
    assert(nabu_cpufreq_sample_ms(&f) == NABU_CPUFREQ_SCREEN_OFF_SAMPLE_MS);
    f.screen_off = false;

    // nabu-cpufreq=2 keeps every domain high through quiet, under the same cap.
    f.pinned = true;
    nabu_cpufreq_step(&f, idle);
    for (unsigned i = 0; i < 2 * NABU_CPUFREQ_HOLD_SAMPLES; i++) assert(!nabu_cpufreq_step(&f, idle));
    assert(khz(NABU_OSM_SMALL) == 1785600 && khz(NABU_OSM_PRIME) == 2956800);
    f.thermal = NABU_THERMAL_HOT;
    assert(nabu_cpufreq_step(&f, idle) == all && khz(NABU_OSM_PRIME) == 825600);
}

static void ddr()
{
    // A 2133 MHz controller clock has a 468 ps period; 547 MHz one of 1828 ps.
    assert(nabu_mccc_khz(468) == 2136752);
    assert(nabu_mccc_khz(1828) == 547045);
    assert(nabu_mccc_khz(0) == 0);
    struct NabuDdrWindow w = {};
    nabu_ddr_sample(&w, 1828);
    nabu_ddr_sample(&w, 468);
    nabu_ddr_sample(&w, 937);
    assert(w.low == 547045 && w.high == 2136752 && w.last == 1067235 && w.raw == 937);
}

static void workload_window()
{
    NabuCpuLoadWindow w = {};
    uint64_t idle[8]; uint32_t load[8] = {};
    NabuCpuDemand small = {true, NABU_PERF_HIGH, 0}, fast = {true, NABU_PERF_HIGH, 0};
    // Each core wakes for 1 ms every 16 ms. A 4 ms maximum sees 25% on
    // alternating cores forever, despite each core doing only 6.25% work.
    // The previous policy therefore never got its required 1 s of quiet.
    for (unsigned sample = 0; sample < 1000; sample++) {
        for (unsigned cpu = 0; cpu < 8; cpu++)
            idle[cpu] = (sample + cpu) % 2 ? 8000 : 7000;
        nabu_cpu_load_sample(&w,8000,idle,8,load);
        uint32_t max_small=0,max_fast=0,sum_small=0,sum_fast=0;
        for(unsigned cpu=0;cpu<8;cpu++) {
            uint32_t &maximum=cpu<4?max_small:max_fast;
            uint32_t &total=cpu<4?sum_small:sum_fast;
            if(load[cpu]>maximum)maximum=load[cpu];total+=load[cpu];
        }
        nabu_cpu_demand(&small,nabu_cpu_pressure(max_small,sum_small));
        nabu_cpu_demand(&fast,nabu_cpu_pressure(max_fast,sum_fast));
        if(sample>=NABU_CPUFREQ_LOAD_SAMPLES+NABU_CPUFREQ_HIGH_HOLD_SAMPLES+NABU_CPUFREQ_MID_HOLD_SAMPLES)
            assert(!small.high && !fast.high);
    }
    for(unsigned cpu=0;cpu<8;cpu++)assert(load[cpu]==6);

    // A continuously busy thread migrating across all four fast cores must
    // still raise within 8 ms (first sample via burst) and stay high.
    w={}; fast={false, NABU_PERF_LOW, 0};
    for(unsigned cpu=0;cpu<8;cpu++)idle[cpu]=8000;
    for(unsigned sample=0;sample<8;sample++)nabu_cpu_load_sample(&w,8000,idle,8,load);
    unsigned raised=0;
    for(unsigned sample=0;sample<100;sample++) {
        for(unsigned cpu=0;cpu<8;cpu++)idle[cpu]=8000;
        idle[4+sample%4]=0;
        nabu_cpu_load_sample(&w,8000,idle,8,load);
        uint32_t maximum=0; uint64_t busy=0;
        for(unsigned cpu=4;cpu<8;cpu++){if(load[cpu]>maximum)maximum=load[cpu];busy+=w.total_busy[cpu];}
        uint32_t total=(uint32_t)(busy*100/w.total_elapsed);
        nabu_cpu_demand_step(&fast,nabu_cpu_pressure(maximum,total),100);
        if(fast.high && !raised)raised=sample+1;
        if(sample>=1)assert(fast.high);
    }
    assert(raised == 1);
    for(unsigned cpu=0;cpu<8;cpu++)idle[cpu]=8000;
    for(unsigned sample=0;sample<8+NABU_CPUFREQ_HIGH_HOLD_SAMPLES+NABU_CPUFREQ_MID_HOLD_SAMPLES;sample++) {
        nabu_cpu_load_sample(&w,8000,idle,8,load);
        uint32_t maximum=0; uint64_t busy=0;
        for(unsigned cpu=4;cpu<8;cpu++){if(load[cpu]>maximum)maximum=load[cpu];busy+=w.total_busy[cpu];}
        uint32_t total=(uint32_t)(busy*100/w.total_elapsed);
        nabu_cpu_demand(&fast,nabu_cpu_pressure(maximum,total));
    }
    assert(!fast.high);

    // Unequal scheduling intervals are weighted by actual time, not equally.
    w={};for(unsigned cpu=0;cpu<8;cpu++)idle[cpu]=0;
    nabu_cpu_load_sample(&w,1000,idle,8,load);
    for(unsigned cpu=0;cpu<8;cpu++)idle[cpu]=9000;
    nabu_cpu_load_sample(&w,9000,idle,8,load);
    for(unsigned cpu=0;cpu<8;cpu++)assert(load[cpu]==10);
    assert(nabu_cpu_pressure(90,100)==90);
    assert(nabu_cpu_pressure(25,100)==50);
    assert(nabu_cpu_pressure(100,400)==100);
}

int main()
{
    decode();
    request();
    demand();
    thermal();
    step();
    ddr();
    workload_window();
    puts("{\"passed\":true,\"groups\":[\"decode\",\"request\",\"demand\",\"thermal\",\"step\",\"ddr\",\"workload-window\"]}");
}
