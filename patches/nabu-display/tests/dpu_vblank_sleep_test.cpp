// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host simulation of NabuDpuVBlank::Core screen-off sleep gating and wake rearm.
#include "NabuDpuVBlank.h"
#include <cstdio>
#include <cstdlib>
#include <map>

// Pull in Core register engine only (no XNU IOKit kernel headers).
#define NABU_DPU_VBLANK_HOST_TEST
#include "../NabuDpuVBlank.cpp"

namespace {
int gFailures = 0;
void checkImpl(bool ok, const char *expr, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL dpu_vblank_sleep_test.cpp:%d: %s\n", line, expr);
        ++gFailures;
    }
}
#define CHECK(x) checkImpl((x), #x, __LINE__)
struct MockMdss {
    std::map<uint32_t, uint32_t> regs;
    uint32_t frame0 = 100, frame1 = 100;
    bool timingOn = true;

    MockMdss() {
        regs[NabuDpuVBlank::Intf1] = 1; // timing enabled
        regs[NabuDpuVBlank::Intf2] = 1;
        regs[NabuDpuVBlank::Intf1 + 0xac] = frame0;
        regs[NabuDpuVBlank::Intf2 + 0xac] = frame1;
        regs[NabuDpuVBlank::RootStatus] = 0;
        regs[NabuDpuVBlank::TopEnable] = 0;
        regs[NabuDpuVBlank::TopStatus] = 0;
    }
    void tickFrame(uint32_t n = 1) {
        frame0 += n;
        frame1 += n;
        regs[NabuDpuVBlank::Intf1 + 0xac] = frame0;
        regs[NabuDpuVBlank::Intf2 + 0xac] = frame1;
        if (regs[NabuDpuVBlank::TopEnable] & NabuDpuVBlank::MasterVSync) {
            regs[NabuDpuVBlank::TopStatus] |= NabuDpuVBlank::MasterVSync | NabuDpuVBlank::SlaveVSync;
            regs[NabuDpuVBlank::RootStatus] |= 1u;
        }
    }
    static bool rd(void *c, uint32_t off, uint32_t *out) {
        auto &m = *static_cast<MockMdss *>(c);
        *out = m.regs[off];
        return true;
    }
    static bool wr(void *c, uint32_t off, uint32_t val) {
        auto &m = *static_cast<MockMdss *>(c);
        if (off == NabuDpuVBlank::TopClear) {
            m.regs[NabuDpuVBlank::TopStatus] &= ~val;
            if ((m.regs[NabuDpuVBlank::TopStatus] & m.regs[NabuDpuVBlank::TopEnable]) == 0) {
                m.regs[NabuDpuVBlank::RootStatus] &= ~1u;
            }
            return true;
        }
        m.regs[off] = val;
        return true;
    }
    static bool bar(void *) { return true; }
};
}

int main() {
    using namespace NabuDpuVBlank;
    MockMdss hw;
    Core::Io io{&hw, MockMdss::rd, MockMdss::wr, MockMdss::bar};
    Core::State st{};

    // 1. Active display: prepare + enable -> 5 frames produce 5 master advances.
    CHECK(Core::prepare(io, st) == None);
    CHECK(Core::enable(io, st) == None);
    CHECK((hw.regs[TopEnable] & Owned) == Owned);
    uint64_t ts = 1000;
    for (int i = 0; i < 5; ++i) {
        hw.tickFrame(1);
        CHECK(Core::interrupt(io, st, ts));
        ts += 8333;
    }
    CHECK(st.sample.fault == None);
    CHECK(st.sample.masterSequence == 5);
    const uint64_t seqBeforeSleep = st.sample.masterSequence;

    // 2. Screen off: disable masks Owned sources; 1200 frames (10 s at 120 Hz) advance
    // hardware timing without firing a single CPU IRQ.
    CHECK(Core::disable(io, st) == None);
    CHECK((hw.regs[TopEnable] & Owned) == 0);
    hw.tickFrame(1200);
    CHECK(hw.regs[RootStatus] == 0); // Zero IRQ asserted during standby!

    // 3. Screen on: rearm rebases counter cleanly so the 1200 standby frames do NOT
    // appear as stale masterSequence jumps or discontinuity faults.
    CHECK(Core::rearm(io, st) == None);
    CHECK((hw.regs[TopEnable] & Owned) == Owned);
    CHECK(st.sample.fault == None);
    CHECK(st.sample.masterSequence == seqBeforeSleep);

    // 4. First real frame after wake advances masterSequence by exactly 1.
    hw.tickFrame(1);
    CHECK(Core::interrupt(io, st, ts + 10000000));
    CHECK(st.sample.fault == None);
    CHECK(st.sample.masterSequence == seqBeforeSleep + 1);

    if (gFailures != 0) {
        std::fprintf(stderr, "dpu_vblank_sleep_test: %d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("{\"passed\":true,\"standby_frames_suppressed\":1200,\"wake_master_seq\":%llu}\n",
                static_cast<unsigned long long>(st.sample.masterSequence));
    return 0;
}
