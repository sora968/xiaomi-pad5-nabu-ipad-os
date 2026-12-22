/* SPDX-License-Identifier: MIT */
/* Host simulation and regression tests for NabuGpuPowerPolicy.h:
 * verifies 1% low-frame instant boost, smooth step-down hysteresis,
 * thermal caps, and screen-off standby power reduction. */
#include "NabuGpuPowerPolicy.h"
#include <cassert>
#include <cstdio>

static void test_instant_low_frame_boost()
{
    NabuGpuPowerState st{};
    st.level = NABU_GPU_OPP_IDLE;

    // A single 6 ms frame spike (approaching 8.33 ms 120 Hz budget) must boost
    // immediately to HIGH without waiting for rolling utilization to climb.
    NabuGpuPowerSample spike{10, 6000, 1, false, 0};
    assert(nabu_gpu_power_step(&st, spike));
    assert(st.level == NABU_GPU_OPP_HIGH);
    assert(st.gxKeepAlive);

    // A 7.5 ms frame spike or heavy submission backlog escalates immediately to MAX.
    NabuGpuPowerSample heavy{20, 7500, 2, false, 0};
    assert(nabu_gpu_power_step(&st, heavy));
    assert(st.level == NABU_GPU_OPP_MAX);
}

static void test_smooth_step_down_hysteresis()
{
    NabuGpuPowerState st{};
    NabuGpuPowerConfig cfg{};
    st.level = NABU_GPU_OPP_MAX;

    NabuGpuPowerSample idle{0, 0, 0, false, 0};
    // MAX -> HIGH after holdMaxSamples
    for (unsigned i = 0; i + 1u < cfg.holdMaxSamples; ++i) {
        assert(!nabu_gpu_power_step(&st, idle, cfg));
        assert(st.level == NABU_GPU_OPP_MAX);
    }
    assert(nabu_gpu_power_step(&st, idle, cfg));
    assert(st.level == NABU_GPU_OPP_HIGH);

    // HIGH -> MED after holdHighSamples
    for (unsigned i = 0; i + 1u < cfg.holdHighSamples; ++i) {
        assert(!nabu_gpu_power_step(&st, idle, cfg));
    }
    assert(nabu_gpu_power_step(&st, idle, cfg));
    assert(st.level == NABU_GPU_OPP_MED);

    // MED -> IDLE after holdMedSamples
    for (unsigned i = 0; i + 1u < cfg.holdMedSamples; ++i) {
        assert(!nabu_gpu_power_step(&st, idle, cfg));
    }
    assert(nabu_gpu_power_step(&st, idle, cfg));
    assert(st.level == NABU_GPU_OPP_IDLE);
}

static void test_screen_off_standby_and_thermal_cap()
{
    NabuGpuPowerState st{};
    st.level = NABU_GPU_OPP_MAX;

    // Screen-off with active in-flight work keeps GX alive until drained.
    NabuGpuPowerSample draining{50, 2000, 1, true, 0};
    nabu_gpu_power_step(&st, draining);
    assert(st.gxKeepAlive);

    // Once drained, screen-off drops immediately to IDLE (257 MHz / 1.8 GB/s) and releases GX keep-alive.
    NabuGpuPowerSample standby{0, 0, 0, true, 0};
    assert(nabu_gpu_power_step(&st, standby));
    assert(st.level == NABU_GPU_OPP_IDLE);
    assert(!st.gxKeepAlive);

    // Screen-on under thermal level 1 caps at HIGH, level 2 caps at MED.
    NabuGpuPowerSample warmHeavy{95, 8000, 5, false, 1};
    assert(nabu_gpu_power_step(&st, warmHeavy));
    assert(st.level == NABU_GPU_OPP_HIGH);
    assert(st.gxKeepAlive);

    NabuGpuPowerSample hotHeavy{95, 8000, 5, false, 2};
    assert(nabu_gpu_power_step(&st, hotHeavy));
    assert(st.level == NABU_GPU_OPP_MED);
}

static void test_workload_power_simulation()
{
    // Simulate 1000 samples: 300 active UI (light/bursty), 700 screen-off standby.
    // Compare total DDR bandwidth-seconds & average GPU kHz vs fixed 675 MHz / 15 GB/s baseline.
    NabuGpuPowerState st{};
    uint64_t dynamicKhzSum = 0;
    uint64_t dynamicDdrSum = 0;
    uint32_t gxAwakeSamples = 0;

    for (unsigned i = 0; i < 1000; ++i) {
        NabuGpuPowerSample s{};
        if (i < 300) {
            const bool burst = (i % 30) < 4;
            s = {burst ? 65u : 22u, burst ? 5800u : 1800u, burst ? 2u : 1u, false, 0};
        } else {
            s = {0, 0, 0, true, 0};
        }
        nabu_gpu_power_step(&st, s);
        dynamicKhzSum += kNabuGpuOppTable[st.level].gpuKhz;
        dynamicDdrSum += kNabuGpuOppTable[st.level].ddrKbps;
        if (st.gxKeepAlive) gxAwakeSamples++;
    }

    const uint64_t fixedKhzSum = 1000ull * 675000ull;
    const uint64_t fixedDdrSum = 1000ull * 15000000ull;
    // Dynamic policy should slash average GPU clock by >45% and DDR vote by >75% over mixed standby.
    assert(dynamicKhzSum * 100 < fixedKhzSum * 55);
    assert(dynamicDdrSum * 100 < fixedDdrSum * 25);
    assert(gxAwakeSamples == 300);

    std::printf(
        "{\"passed\":true,\"groups\":[\"instant-boost\",\"step-down\",\"standby-thermal\",\"power-sim\"],"
        "\"avg_gpu_khz\":%llu,\"fixed_gpu_khz\":675000,"
        "\"avg_ddr_kbps\":%llu,\"fixed_ddr_kbps\":15000000,"
        "\"gx_awake_samples\":%u}\n",
        static_cast<unsigned long long>(dynamicKhzSum / 1000),
        static_cast<unsigned long long>(dynamicDdrSum / 1000),
        gxAwakeSamples);
}

int main()
{
    test_instant_low_frame_boost();
    test_smooth_step_down_hysteresis();
    test_screen_off_standby_and_thermal_cap();
    test_workload_power_simulation();
    return 0;
}
